#pragma once

namespace retained
{
// A rejected object anywhere in the first minimum slots rules out every
// earlier start in that window. Once the window is valid, grow in order.
// No eligibility result survives this traversal.
template<unsigned Minimum, class Inspect, class Split, class Emit>
void FindRuns(unsigned size, Inspect inspect, Split split, Emit emit)
{
    static_assert(Minimum > 0);
    unsigned begin = 0;
    while (size - begin >= Minimum)
    {
        unsigned end = begin + Minimum;
        unsigned draws = 0;
        unsigned cursor = end;
        while (cursor != begin)
        {
            const unsigned n = inspect(--cursor);
            if (!n)
            {
                begin = cursor + 1;
                break;
            }
            draws += n;
        }
        if (cursor != begin) continue;
        while (end < size && !split(end-1, end-begin))
        {
            const unsigned n = inspect(end);
            if (!n) break;
            draws += n;
            ++end;
        }
        emit(begin, end, draws);
        begin = end;
    }
}
}
