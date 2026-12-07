#include "app/preferences.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "common/strings.h"

namespace pip {
namespace {

constexpr std::array<std::pair<Role, const char*>, 8> kRoleKeys{{
    {Role::kHeavy, "heavy"},
    {Role::kInfantry3, "infantry_3"},
    {Role::kInfantry4, "infantry_4"},
    {Role::kInfantry5, "infantry_5"},
    {Role::kAerial, "aerial"},
    {Role::kSentry, "sentry"},
    {Role::kDart, "dart"},
    {Role::kRadar, "radar"},
}};

constexpr std::array<std::pair<Role, const char*>, 8> kRoleNames{{
    {Role::kHeavy, "重装"},
    {Role::kInfantry3, "步兵 3 号"},
    {Role::kInfantry4, "步兵 4 号"},
    {Role::kInfantry5, "步兵 5 号"},
    {Role::kAerial, "空中系统"},
    {Role::kSentry, "哨兵"},
    {Role::kDart, "飞镖"},
    {Role::kRadar, "雷达"},
}};

constexpr std::array<std::pair<UiSize, const char*>, 3> kUiKeys{{
    {UiSize::kSmall, "small"},
    {UiSize::kMedium, "medium"},
    {UiSize::kLarge, "large"},
}};

std::string Trim(std::string text) {
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    text.erase(text.begin(), std::find_if_not(text.begin(), text.end(), is_space));
    text.erase(std::find_if_not(text.rbegin(), text.rend(), is_space).base(), text.end());
    return text;
}

/** 只接受严格四点十进制 IPv4，避免 "1.2.3" 或带空格的地址进入 socket 绑定。 */
bool IsIpv4Literal(const std::string& text) {
    int part = 0;
    int digits = 0;
    int value = 0;
    for (const char c : text) {
        if (c == '.') {
            if (digits == 0 || value > 255 || part >= 3) {
                return false;
            }
            ++part;
            digits = 0;
            value = 0;
            continue;
        }
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
        ++digits;
        if (digits > 3) {
            return false;
        }
    }
    return part == 3 && digits > 0 && value <= 255;
}

}  // namespace

const std::vector<RobotOption>& RobotOptions() {
    static const std::vector<RobotOption> options = [] {
        std::vector<RobotOption> result;
        const std::array<Role, 8> roles = {Role::kHeavy,     Role::kInfantry3, Role::kInfantry4,
                                          Role::kInfantry5, Role::kAerial,    Role::kSentry,
                                          Role::kDart,      Role::kRadar};
        for (const Team team : {Team::kRed, Team::kBlue}) {
            for (const Role role : roles) {
                const std::uint32_t robot_id = RobotIdFor(team, role);
                const char* role_name = "重装";
                for (const auto& [key, name] : kRoleNames) {
                    if (key == role) {
                        role_name = name;
                        break;
                    }
                }
                const std::string prefix = team == Team::kRed ? "红方 · " : "蓝方 · ";
                result.push_back(RobotOption{team, role, robot_id, prefix + role_name});
            }
        }
        return result;
    }();
    return options;
}

std::uint32_t RobotIdFor(Team team, Role role, bool* found) {
    int number = 0;
    switch (role) {
        case Role::kHeavy:
            number = 1;
            break;
        case Role::kInfantry3:
            number = 3;
            break;
        case Role::kInfantry4:
            number = 4;
            break;
        case Role::kInfantry5:
            number = 5;
            break;
        case Role::kAerial:
            number = 6;
            break;
        case Role::kSentry:
            number = 7;
            break;
        case Role::kDart:
            number = 8;
            break;
        case Role::kRadar:
            number = 9;
            break;
    }
    if (found) {
        *found = true;
    }
    // 官方附录：红方 1–9，蓝方 101–109；2/102 保留，不产生身份。
    return static_cast<std::uint32_t>(number + (team == Team::kBlue ? 100 : 0));
}

bool IsValidRobotId(std::uint32_t robot_id) {
    for (const auto& option : RobotOptions()) {
        if (option.robot_id == robot_id) {
            return true;
        }
    }
    return false;
}

const char* ToKey(Team team) { return team == Team::kRed ? "red" : "blue"; }

const char* ToKey(Role role) {
    for (const auto& [key, text] : kRoleKeys) {
        if (key == role) {
            return text;
        }
    }
    return "infantry_3";
}

const char* ToKey(UiSize size) {
    for (const auto& [key, text] : kUiKeys) {
        if (key == size) {
            return text;
        }
    }
    return "medium";
}

const char* ToKey(GameMode mode) {
    switch (mode) {
        case GameMode::kRmul:
            return "rmul";
        case GameMode::kRmuc:
            return "rmuc";
        case GameMode::kNone:
            break;
    }
    return "none";
}

Team ParseTeam(const std::string& key, Team fallback) {
    if (key == "red") {
        return Team::kRed;
    }
    if (key == "blue") {
        return Team::kBlue;
    }
    return fallback;
}

Role ParseRole(const std::string& key, Role fallback) {
    for (const auto& [role, text] : kRoleKeys) {
        if (key == text) {
            return role;
        }
    }
    return fallback;
}

UiSize ParseUiSize(const std::string& key, UiSize fallback) {
    for (const auto& [size, text] : kUiKeys) {
        if (key == text) {
            return size;
        }
    }
    return fallback;
}

GameMode ParseGameMode(const std::string& key, GameMode fallback) {
    if (key == "rmul") {
        return GameMode::kRmul;
    }
    if (key == "rmuc") {
        return GameMode::kRmuc;
    }
    if (key == "none") {
        return GameMode::kNone;
    }
    return fallback;
}

PreferenceStore::PreferenceStore(std::wstring path)
    : path_(path.empty() ? DefaultPath() : std::move(path)) {}

std::wstring PreferenceStore::DefaultPath() {
    wchar_t buffer[MAX_PATH * 2]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer,
                                                 static_cast<DWORD>(std::size(buffer)));
    std::wstring base;
    if (length > 0 && length < std::size(buffer)) {
        base.assign(buffer, length);
    } else {
        base = L".";  // 极端环境下退回进程当前目录；调用方会在日志中暴露该降级。
    }
    return base + L"\\PIP\\PIPClientMfc\\settings.ini";
}

bool PreferenceStore::Load(Preferences* out, std::wstring* error) {
    if (!out) {
        if (error) {
            *error = L"内部错误：偏好输出为空";
        }
        return false;
    }

    std::ifstream stream(std::filesystem::path(path_), std::ios::binary);
    if (!stream) {
        // 首次启动没有配置文件是正常状态；使用默认值但保留错误提示以免静默覆盖。
        *out = Preferences{};
        if (error) {
            error->clear();
        }
        return true;
    }

    std::stringstream buffer;
    buffer << stream.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);  // 容忍编辑器写入的 UTF-8 BOM。
    }

    Preferences parsed;
    bool parsed_ok = true;
    std::string parse_error;

    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        line = Trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            parsed_ok = false;
            parse_error = "缺少 '=' 的行: " + line;
            break;
        }
        const std::string key = Trim(line.substr(0, separator));
        const std::string value = Trim(line.substr(separator + 1));

        const auto to_int = [&](long long* out_value, long long low, long long high) {
            try {
                const long long number = std::stoll(value);
                if (number < low || number > high) {
                    return false;
                }
                *out_value = number;
                return true;
            } catch (...) {
                return false;
            }
        };

        if (key == "session.interface") {
            parsed.session.interface_name = value;
        } else if (key == "session.local_address") {
            parsed.session.local_address = value;
        } else if (key == "session.broker_host") {
            parsed.session.broker_host = value;
        } else if (key == "session.broker_port") {
            long long number = 0;
            if (!to_int(&number, 1, 65535)) {
                parsed_ok = false;
                parse_error = "session.broker_port 非法: " + value;
                break;
            }
            parsed.session.broker_port = static_cast<std::uint16_t>(number);
        } else if (key == "session.team") {
            parsed.session.team = ParseTeam(value, parsed.session.team);
        } else if (key == "session.role") {
            parsed.session.role = ParseRole(value, parsed.session.role);
        } else if (key == "session.robot_id") {
            long long number = 0;
            if (!to_int(&number, 0, 999)) {
                parsed_ok = false;
                parse_error = "session.robot_id 非法: " + value;
                break;
            }
            parsed.session.robot_id = static_cast<std::uint32_t>(number);
        } else if (key == "video.address") {
            parsed.video.address = value;
        } else if (key == "video.port") {
            long long number = 0;
            if (!to_int(&number, 1, 65535)) {
                parsed_ok = false;
                parse_error = "video.port 非法: " + value;
                break;
            }
            parsed.video.port = static_cast<std::uint16_t>(number);
        } else if (key == "video.index_base") {
            long long number = 0;
            if (!to_int(&number, 0, 1)) {
                parsed_ok = false;
                parse_error = "video.index_base 非法: " + value;
                break;
            }
            parsed.video.index_base = static_cast<int>(number);
        } else if (key == "serial.port_name") {
            parsed.serial.port_name = value;
        } else if (key == "serial.baud_rate") {
            long long number = 0;
            if (!to_int(&number, 9600, 4000000)) {
                parsed_ok = false;
                parse_error = "serial.baud_rate 非法: " + value;
                break;
            }
            parsed.serial.baud_rate = static_cast<std::uint32_t>(number);
        } else if (key == "input.sensitivity") {
            try {
                const double number = std::stod(value);
                if (!(number >= 0.05 && number <= 10.0)) {
                    throw std::out_of_range("sensitivity");
                }
                parsed.input.sensitivity = number;
            } catch (...) {
                parsed_ok = false;
                parse_error = "input.sensitivity 非法: " + value;
                break;
            }
        } else if (key == "input.invert_y") {
            parsed.input.invert_y = (value == "1" || value == "true");
        } else if (key == "input.frequency") {
            long long number = 0;
            if (!to_int(&number, 75, 200)) {
                parsed_ok = false;
                parse_error = "input.frequency 非法: " + value;
                break;
            }
            parsed.input.frequency = static_cast<int>(number);
        } else if (key == "ui.size") {
            parsed.ui_size = ParseUiSize(value, parsed.ui_size);
        } else if (key == "ui.motion") {
            parsed.motion_enabled = (value == "1" || value == "true");
        } else if (key == "ui.full_screen") {
            parsed.full_screen = (value == "1" || value == "true");
        } else if (key == "ui.vertical_sync") {
            parsed.vertical_sync = (value == "1" || value == "true");
        } else if (key == "ui.last_mode") {
            parsed.last_mode = ParseGameMode(value, parsed.last_mode);
        }
        // 未知键直接忽略，便于前向兼容；不因多出字段拒绝整份配置。
    }

    if (!parsed_ok) {
        if (error) {
            *error = L"配置文件损坏: " + ToWide(parse_error);
        }
        *out = Preferences{};
        return false;
    }

    // 语义校验在解析之后统一执行，任何一项不合法都整体回退默认值。
    if (!IsIpv4Literal(parsed.session.local_address) || parsed.session.local_address == "0.0.0.0" ||
        !IsIpv4Literal(parsed.video.address) || parsed.session.broker_host.empty() ||
        (parsed.session.robot_id != 0 && !IsValidRobotId(parsed.session.robot_id))) {
        if (error) {
            *error = L"配置值超出允许范围（地址或机器人身份）";
        }
        *out = Preferences{};
        return false;
    }

    *out = parsed;
    if (error) {
        error->clear();
    }
    return true;
}

bool PreferenceStore::Save(const Preferences& preferences, std::wstring* error) {
    const std::filesystem::path target(path_);
    std::error_code code;
    std::filesystem::create_directories(target.parent_path(), code);

    std::ostringstream text;
    text << "# PIP Client MFC 本地偏好，UTF-8；由客户端生成，可手工编辑。\n";
    text << "session.interface=" << preferences.session.interface_name << '\n';
    text << "session.local_address=" << preferences.session.local_address << '\n';
    text << "session.broker_host=" << preferences.session.broker_host << '\n';
    text << "session.broker_port=" << preferences.session.broker_port << '\n';
    text << "session.team=" << ToKey(preferences.session.team) << '\n';
    text << "session.role=" << ToKey(preferences.session.role) << '\n';
    text << "session.robot_id=" << preferences.session.robot_id << '\n';
    text << "video.address=" << preferences.video.address << '\n';
    text << "video.port=" << preferences.video.port << '\n';
    text << "video.index_base=" << preferences.video.index_base << '\n';
    text << "serial.port_name=" << preferences.serial.port_name << '\n';
    text << "serial.baud_rate=" << preferences.serial.baud_rate << '\n';
    text << "input.sensitivity=" << preferences.input.sensitivity << '\n';
    text << "input.invert_y=" << (preferences.input.invert_y ? 1 : 0) << '\n';
    text << "input.frequency=" << preferences.input.frequency << '\n';
    text << "ui.size=" << ToKey(preferences.ui_size) << '\n';
    text << "ui.motion=" << (preferences.motion_enabled ? 1 : 0) << '\n';
    text << "ui.full_screen=" << (preferences.full_screen ? 1 : 0) << '\n';
    text << "ui.vertical_sync=" << (preferences.vertical_sync ? 1 : 0) << '\n';
    text << "ui.last_mode=" << ToKey(preferences.last_mode) << '\n';

    const std::filesystem::path temporary = target.wstring() + L".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            if (error) {
                *error = L"无法写入临时配置文件: " + temporary.wstring();
            }
            return false;
        }
        const std::string bytes = text.str();
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        stream.flush();
        if (!stream) {
            if (error) {
                *error = L"写入临时配置文件失败: " + temporary.wstring();
            }
            return false;
        }
    }

    // MoveFileEx 同卷替换是原子的：失败时旧配置文件保持原样，不会出现半份配置。
    if (!MoveFileExW(temporary.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        if (error) {
            *error = L"替换配置文件失败: " + target.wstring();
        }
        return false;
    }

    if (error) {
        error->clear();
    }
    return true;
}

}  // namespace pip
