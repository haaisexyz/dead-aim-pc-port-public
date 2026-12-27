#pragma once

typedef struct {
    unsigned long frame;
    float distance, limits[4];
} ShoulderDistance;

// Keep a short history of actual obstructions. A grazing ray can miss for
// several ticks. A shorter clear aiming boom must not count as a wall.
static float shoulder_distance(ShoulderDistance *s, unsigned long now,
                               int cut, float range, float want)
{
    unsigned long elapsed = now - s->frame;
    if (cut || elapsed > 3) {
        for (int i = 0; i < 4; ++i) s->limits[i] = 1e9f;
        s->distance = want;
    } else {
        for (unsigned long i = 1; i <= elapsed; ++i)
            s->limits[(s->frame + i) & 3] = 1e9f;
    }
    if (want < range && want < s->limits[now & 3])
        s->limits[now & 3] = want;
    for (int i = 0; i < 4; ++i)
        if (s->limits[i] < want) want = s->limits[i];
    if (want < s->distance) s->distance = want;
    else if (elapsed) s->distance += (want - s->distance) * 0.16f;
    s->frame = now;
    return s->distance;
}
