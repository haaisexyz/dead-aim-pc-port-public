#include <assert.h>
#include "../recomp/shoulder_distance.h"

int main(void)
{
    ShoulderDistance s = {0};
    assert(shoulder_distance(&s, 1, 1, 25, 25) == 25);
    for (unsigned long t = 2; t < 102; ++t)
        assert(shoulder_distance(&s, t, 0, 25, t % 4 == 2 ? 10 : 25) == 10);
    float released = shoulder_distance(&s, 102, 0, 25, 25);
    assert(released > 10 && released < 13);
    assert(shoulder_distance(&s, 102, 0, 25, 25) == released);
    assert(shoulder_distance(&s, 102, 0, 25, 2) == 2);
    assert(shoulder_distance(&s, 103, 1, 25, 25) == 25);
    assert(shoulder_distance(&s, 104, 0, 15, 15) == 15);
    assert(shoulder_distance(&s, 105, 0, 25, 25) > 15);
    assert(shoulder_distance(&s, 106, 0, 25, 0) == 0);
    assert(shoulder_distance(&s, 110, 0, 25, 25) == 25);
    return 0;
}
