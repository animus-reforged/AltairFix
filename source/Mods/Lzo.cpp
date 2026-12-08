#include "Mods/Lzo.h"

#include <utility>

namespace AltairFix::Game::Lzo
{
    // NOLINTNEXTLINE(readability-function-size, readability-function-cognitive-complexity) - compact LZO1X state machine
    bool Decompress(const std::uint8_t* source, std::size_t sourceSize, std::uint8_t* destination, std::size_t destinationSize, std::size_t& written)
    {
        const std::uint8_t* ip = source;
        const std::uint8_t* ipEnd = source + sourceSize;
        std::uint8_t* op = destination;
        std::uint8_t* opEnd = destination + destinationSize;
        std::size_t t = 0;
        const std::uint8_t* match = nullptr;
        written = 0;

        if (sourceSize < 3U)
        {
            return false;
        }

        if (static_cast<std::uint32_t>(*ip) > 17U)
        {
            t = static_cast<std::uint32_t>(*ip++) - 17U;
            if (t < 4U)
            {
                goto match_next;
            }
            if (std::cmp_greater(t, ipEnd - ip) || std::cmp_greater(t, opEnd - op))
            {
                return false;
            }
            do
            {
                *op++ = *ip++;
            } while (--t > 0);
            goto first_literal_run;
        }

        while (true)
        {
            if (ip >= ipEnd)
            {
                return false;
            }
            t = *ip++;
            if (t >= 16U)
            {
                goto match;
            }
            if (t == 0U)
            {
                while (ip < ipEnd && *ip == 0)
                {
                    t += 255U;
                    ++ip;
                }
                if (ip >= ipEnd)
                {
                    return false;
                }
                t += 15U + *ip++;
            }
            if (t + 3U > static_cast<std::size_t>(ipEnd - ip) || t + 3U > static_cast<std::size_t>(opEnd - op))
            {
                return false;
            }
            *op++ = *ip++;
            *op++ = *ip++;
            *op++ = *ip++;
            do
            {
                *op++ = *ip++;
            } while (--t > 0);

        first_literal_run:
            if (ip >= ipEnd)
            {
                return false;
            }
            t = *ip++;
            if (t >= 16U)
            {
                goto match;
            }
            match = op - (1 + 0x0800);
            match -= t >> 2U;
            if (ip >= ipEnd)
            {
                return false;
            }
            match -= *ip++ << 2U;
            if (match < destination || op + 3U > opEnd)
            {
                return false;
            }
            *op++ = *match++;
            *op++ = *match++;
            *op++ = *match;
            goto match_done;

            while (true)
            {
            match:
                if (t >= 64U)
                {
                    match = op - 1;
                    match -= (t >> 2U) & 7U;
                    if (ip >= ipEnd)
                    {
                        return false;
                    }
                    match -= *ip++ << 3U;
                    t = (t >> 5U) - 1U;
                    goto copy_match;
                }
                if (t >= 32U)
                {
                    t &= 31U;
                    if (t == 0U)
                    {
                        while (ip < ipEnd && *ip == 0)
                        {
                            t += 255U;
                            ++ip;
                        }
                        if (ip >= ipEnd)
                        {
                            return false;
                        }
                        t += 31U + *ip++;
                    }
                    if (ip + 1U >= ipEnd)
                    {
                        return false;
                    }
                    match = op - 1;
                    match -= (ip[0] >> 2U) + (ip[1] << 6U);
                    ip += 2;
                }
                else if (t >= 16U)
                {
                    match = op;
                    match -= (t & 8U) << 11U;
                    t &= 7U;
                    if (t == 0U)
                    {
                        while (ip < ipEnd && *ip == 0)
                        {
                            t += 255U;
                            ++ip;
                        }
                        if (ip >= ipEnd)
                        {
                            return false;
                        }
                        t += 7U + *ip++;
                    }
                    if (ip + 1U >= ipEnd)
                    {
                        return false;
                    }
                    match -= (ip[0] >> 2U) + (ip[1] << 6U);
                    ip += 2;
                    if (match == op)
                    {
                        goto eof_found;
                    }
                    match -= 0x4000;
                }
                else
                {
                    match = op - 1;
                    match -= t >> 2U;
                    if (ip >= ipEnd)
                    {
                        return false;
                    }
                    match -= *ip++ << 2U;
                    if (match < destination || op + 2U > opEnd)
                    {
                        return false;
                    }
                    *op++ = *match++;
                    *op++ = *match;
                    goto match_done;
                }
                if (match < destination || t + 2U > static_cast<std::size_t>(opEnd - op))
                {
                    return false;
                }
            copy_match:
                *op++ = *match++;
                *op++ = *match++;
                do
                {
                    *op++ = *match++;
                } while (--t > 0);

            match_done:
                t = static_cast<std::uint32_t>(ip[-2]) & 3U;
                if (t == 0U)
                {
                    break;
                }
            match_next:
                if (std::cmp_greater(t, ipEnd - ip) || std::cmp_greater(t, opEnd - op))
                {
                    return false;
                }
                *op++ = *ip++;
                if (t > 1U)
                {
                    *op++ = *ip++;
                    if (t > 2U)
                    {
                        *op++ = *ip++;
                    }
                }
                if (ip >= ipEnd)
                {
                    return false;
                }
                t = *ip++;
            }
        }

    eof_found:
        written = static_cast<std::size_t>(op - destination);
        return true;
    }
} // namespace AltairFix::Game::Lzo
