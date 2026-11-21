#pragma once
// Save states: every part of the console writes its state into a Stream, or reads it back, with the same function
// (Do for each field). A state is only good for the build that made it (function pointers of scheduled events are
// kept as offsets in the program), which the file's header records.
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <type_traits>
#include <vector>

namespace psx::state
{
    class Stream
    {
    public:
        // Writing appends to 'data'; reading takes from it.
        Stream(std::vector<uint8_t>& data, bool loading) : m_data(data), m_loading(loading) {}

        bool Loading() const { return m_loading; }
        bool Ok() const { return m_ok; }
        void Fail() { m_ok = false; }

        void Bytes(void* p, size_t n)
        {
            if (!m_loading)
            {
                const uint8_t* b = static_cast<const uint8_t*>(p);
                m_data.insert(m_data.end(), b, b + n);
                return;
            }
            if (!m_ok || m_pos + n > m_data.size())
            {
                m_ok = false;
                return;
            }
            memcpy(p, m_data.data() + m_pos, n);
            m_pos += n;
        }

        template <class T>
        void Do(T& v)
        {
            static_assert(std::is_trivially_copyable_v<T>, "only plain data");
            Bytes(&v, sizeof(T));
        }

        template <class T>
        void Do(std::vector<T>& v)
        {
            uint32_t n = uint32_t(v.size());
            Do(n);
            if (m_loading)
            {
                if (!m_ok || n > (1u << 28))
                {
                    m_ok = false;
                    return;
                }
                v.resize(n);
            }
            if constexpr (std::is_trivially_copyable_v<T>)
            {
                if (n)
                    Bytes(v.data(), size_t(n) * sizeof(T));
            }
            else
                for (T& x : v)
                    Do(x);
        }

        template <class T>
        void Do(std::deque<T>& d)
        {
            std::vector<T> v(d.begin(), d.end());
            Do(v);
            if (m_loading)
                d.assign(v.begin(), v.end());
        }

        void Do(std::string& s)
        {
            uint32_t n = uint32_t(s.size());
            Do(n);
            if (m_loading)
            {
                if (!m_ok || n > (1u << 20))
                {
                    m_ok = false;
                    return;
                }
                s.resize(n);
            }
            if (n)
                Bytes(s.data(), n);
        }

        // A marker between the parts, so a state that doesn't match this build stops at the first part that differs.
        void Section(uint32_t tag)
        {
            uint32_t t = tag;
            Do(t);
            if (m_loading && t != tag)
                m_ok = false;
        }

        // Pointers to this program's functions, as offsets from the program's start.
        template <class Fn>
        void Function(Fn& fn)
        {
            int64_t offset = fn ? int64_t(reinterpret_cast<uintptr_t>(fn)) - int64_t(Base()) : INT64_MIN;
            Do(offset);
            if (m_loading)
                fn = offset == INT64_MIN ? nullptr : reinterpret_cast<Fn>(uintptr_t(int64_t(Base()) + offset));
        }

        static uintptr_t Base();

    private:
        std::vector<uint8_t>& m_data;
        bool m_loading;
        bool m_ok = true;
        size_t m_pos = 0;
    };

    constexpr uint32_t Tag(const char (&s)[5]) { return uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24; }

    // The game's own additions (the English text's state), registered by the game.
    extern void (*g_gameState)(Stream& s);

    // The whole console. Call only between blocks (from the dispatcher's loop, not from inside a guest call).
    void SaveAll(std::vector<uint8_t>& out);
    bool LoadAll(const std::vector<uint8_t>& in);
}
