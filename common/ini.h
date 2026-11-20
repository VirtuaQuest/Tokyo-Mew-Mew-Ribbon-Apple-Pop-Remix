#pragma once
// A small INI file: [Section] then Key=Value lines. Keeps comments and order when saved.
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace ini
{
    class File
    {
    public:
        bool Load(const std::filesystem::path& path)
        {
            m_lines.clear();
            std::ifstream in(path);
            if (!in)
                return false;
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                m_lines.push_back(line);
            }
            return true;
        }

        bool Save(const std::filesystem::path& path) const
        {
            std::error_code ec;
            if (path.has_parent_path())
                std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::trunc);
            if (!out)
                return false;
            for (const std::string& l : m_lines)
                out << l << "\n";
            return bool(out);
        }

        std::string Get(const std::string& section, const std::string& key, const std::string& fallback = "") const
        {
            std::string current;
            for (const std::string& raw : m_lines)
            {
                std::string l = Trim(raw);
                if (l.empty() || l[0] == ';' || l[0] == '#')
                    continue;
                if (l.front() == '[' && l.back() == ']')
                {
                    current = l.substr(1, l.size() - 2);
                    continue;
                }
                size_t eq = l.find('=');
                if (eq != std::string::npos && Same(current, section) && Same(Trim(l.substr(0, eq)), key))
                    return Trim(l.substr(eq + 1));
            }
            return fallback;
        }

        int GetInt(const std::string& section, const std::string& key, int fallback) const
        {
            std::string v = Get(section, key);
            if (v.empty())
                return fallback;
            try
            {
                return std::stoi(v);
            }
            catch (...)
            {
                return fallback;
            }
        }

        bool GetBool(const std::string& section, const std::string& key, bool fallback) const
        {
            std::string v = Get(section, key);
            if (v.empty())
                return fallback;
            return v == "1" || v == "true" || v == "yes" || v == "on";
        }

        void Set(const std::string& section, const std::string& key, const std::string& value)
        {
            std::string current;
            int sectionEnd = -1;
            for (size_t i = 0; i < m_lines.size(); i++)
            {
                std::string l = Trim(m_lines[i]);
                if (!l.empty() && l.front() == '[' && l.back() == ']')
                {
                    current = l.substr(1, l.size() - 2);
                    continue;
                }
                if (Same(current, section))
                {
                    sectionEnd = int(i);
                    size_t eq = l.find('=');
                    if (eq != std::string::npos && l[0] != ';' && Same(Trim(l.substr(0, eq)), key))
                    {
                        m_lines[i] = key + "=" + value;
                        return;
                    }
                }
            }
            if (sectionEnd < 0)
            {
                bool found = false;
                for (size_t i = 0; i < m_lines.size(); i++)
                    if (Same(Trim(m_lines[i]), "[" + section + "]"))
                    {
                        sectionEnd = int(i);
                        found = true;
                    }
                if (!found)
                {
                    if (!m_lines.empty() && !m_lines.back().empty())
                        m_lines.push_back("");
                    m_lines.push_back("[" + section + "]");
                    m_lines.push_back(key + "=" + value);
                    return;
                }
            }
            m_lines.insert(m_lines.begin() + sectionEnd + 1, key + "=" + value);
        }

        void SetInt(const std::string& section, const std::string& key, int value) { Set(section, key, std::to_string(value)); }
        void SetBool(const std::string& section, const std::string& key, bool value) { Set(section, key, value ? "1" : "0"); }

    private:
        static std::string Trim(const std::string& s)
        {
            size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }
        static bool Same(const std::string& a, const std::string& b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); i++)
                if (tolower(uint8_t(a[i])) != tolower(uint8_t(b[i])))
                    return false;
            return true;
        }
        std::vector<std::string> m_lines;
    };
}
