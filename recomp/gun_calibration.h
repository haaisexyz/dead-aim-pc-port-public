#pragma once
// Raw positions at 15% and 85% of the game viewport, in ten-thousandths.
typedef struct { int left, top, right, bottom; } GunCalibration;
static const GunCalibration gun_identity = {1500,1500,8500,8500};
static inline int gun_valid(GunCalibration c)
{
    return c.left >= 0 && c.left <= 3500 && c.top >= 0 && c.top <= 3500 &&
           c.right >= 6500 && c.right <= 10000 && c.bottom >= 6500 && c.bottom <= 10000;
}
static inline int gun_axis(int p, int size, int low, int high)
{
    if (p < 0 || p >= size) return p;
    double q = size * .15 + (p * 10000.0 - low * (double)size) * .7 / (high - low);
    return q < 0 ? 0 : q >= size - 1 ? size - 1 : (int)(q + .5);
}
