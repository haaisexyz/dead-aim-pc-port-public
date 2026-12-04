#pragma once

namespace dx_output {
const char shader[] = R"(
Texture2D<float4> image : register(t0);
#ifdef DX12_OUTPUT
SamplerState sceneSampler : register(s0);
#endif
cbuffer Output : register(b0) {
    int4 region;
    int height;
    float sharpness;
    float grade;      // modern look strength (0 = original image)
    float vignette;
#ifdef DX12_OUTPUT
    int nativeInput;
#endif
};

float4 VS(uint vertex : SV_VertexID) : SV_Position {
    return float4(vertex == 1 ? 3 : -1, vertex == 2 ? -3 : 1, 0, 1);
}

float3 pixel(int2 p) {
#ifdef DX12_OUTPUT
    if (nativeInput) {
        const float2 uv = (float2(p - region.xy) + 0.5) / float2(region.zw - region.xy + 1);
        return image.SampleLevel(sceneSampler, uv, 0).rgb;
    }
#endif
    // OpenGL's first texture row is at the bottom, while DXGI's is at the top.
    return image.Load(int3(p.x, height - 1 - p.y, 0)).rgb;
}

float3 inside(int2 p) {
    return pixel(clamp(p, region.xy, region.zw));
}

float4 PS(float4 position : SV_Position) : SV_Target {
    int2 p = int2(position.xy);
    float3 center = pixel(p);
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const bool in_image = all(p >= region.xy) && all(p <= region.zw);
    [branch] if (sharpness > 0 && in_image) {
        float3 left = pixel(int2(max(p.x - 1, region.x), p.y));
        float3 right = pixel(int2(min(p.x + 1, region.z), p.y));
        float3 up = pixel(int2(p.x, max(p.y - 1, region.y)));
        float3 down = pixel(int2(p.x, min(p.y + 1, region.w)));
        float3 low = min(center, min(min(left, right), min(up, down)));
        float3 high = max(center, max(max(left, right), max(up, down)));
        float contrast = dot(high - low, luma);
        // Emphasize fine detail while reducing the extra gain along strong edges.
        float gain = sharpness * (1.0 - smoothstep(0.08, 0.38, contrast));
        float detail = dot(center - (left + right + up + down) * 0.25, luma);
        center = clamp(center + detail * gain, low, high);
    }
    [branch] if (grade > 0 && in_image) {
        // Local contrast ("clarity"): compare with a wide, cheap ring blur so surfaces
        // gain depth without the haloing of a small-kernel sharpen. Strongest in the
        // midtones; deep shadows and highlights keep their original values.
        const int2 size = region.zw - region.xy + 1;
        const int r = max(2, size.y / 220);
        float3 ring = inside(p + int2(r, 0)) + inside(p - int2(r, 0)) +
                      inside(p + int2(0, r)) + inside(p - int2(0, r));
        const int d = max(1, (r * 7) / 10);
        ring += inside(p + int2(d, d)) + inside(p - int2(d, d)) +
                inside(p + int2(d, -d)) + inside(p + int2(-d, d));
        const float blur = dot(ring * 0.125, luma);
        float l = dot(center, luma);
        const float mid = smoothstep(0.02, 0.18, l) * (1.0 - smoothstep(0.70, 0.98, l));
        const float boosted = max(0.0, l + clamp(l - blur, -0.08, 0.08) * 0.55 * grade * mid);
        center *= boosted / max(l, 0.0001);
        // Gentle saturation that spares skin-like hues and near-greys.
        l = dot(center, luma);
        const float chroma = max(center.r, max(center.g, center.b)) - min(center.r, min(center.g, center.b));
        center = lerp(float3(l, l, l), center, 1.0 + 0.12 * grade * (1.0 - smoothstep(0.25, 0.6, chroma)));
        // Soft vignette toward the corners of the game image.
        const float2 uv = (float2(p - region.xy) + 0.5) / float2(size) - 0.5;
        const float edge = dot(uv * float2(1.0, float(size.y) / float(size.x) * 1.35), uv) * 2.2;
        center *= 1.0 - vignette * smoothstep(0.18, 0.85, edge);
        center = saturate(center);
    }
    return float4(center, 1);
}
)";
}
