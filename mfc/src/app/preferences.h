#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pip {

/** 比赛阵营；编号偏移见 RobotIdFor。 */
enum class Team { kRed, kBlue };

/** RMUL 兵种；与官方附录机器人编号一一对应，不能只按兵种推定唯一身份。 */
enum class Role {
    kHeavy,      ///< 重装（1/101）
    kInfantry3,  ///< 步兵 3 号（3/103）
    kInfantry4,  ///< 步兵 4 号（4/104）
    kInfantry5,  ///< 步兵 5 号（5/105）
    kAerial,     ///< 空中系统（6/106）
    kSentry,     ///< 哨兵（7/107）
    kDart,       ///< 飞镖（8/108）
    kRadar,      ///< 雷达（9/109）
};

/** 界面档位；只缩放字号和控件，不改变窗口尺寸。 */
enum class UiSize { kSmall, kMedium, kLarge };

/** 赛事模式；kNone 表示尚未选择。 */
enum class GameMode { kNone, kRmul, kRmuc };

/** 机器人身份选项，供设置页下拉框直接展示。 */
struct RobotOption {
    Team team;
    Role role;
    std::uint32_t robot_id;
    std::string display_name;  ///< UTF-8，形如 "蓝方 · 步兵 3 号"。
};

/** 返回固定 8 项 × 2 阵营的身份表；顺序稳定，下拉框可按下标使用。 */
const std::vector<RobotOption>& RobotOptions();

/**
 * 按阵营和兵种返回官方机器人编号（红方 1–9，蓝方 101–109）。
 *
 * @param found 可为空；找到时写入 true。
 * @return 未找到返回 0。
 */
std::uint32_t RobotIdFor(Team team, Role role, bool* found = nullptr);

/** 判断编号是否为官方附录列出的自定义终端可用身份。 */
bool IsValidRobotId(std::uint32_t robot_id);

/**
 * 唯一一套本地连接配置，不作为官方 payload。
 *
 * 默认值采用官方约定（终端 192.168.12.2，服务器 192.168.12.1:3333），均可修改。
 */
struct SessionSettings {
    std::string interface_name;            ///< 系统网卡名称，用于展示与匹配本地地址。
    std::string local_address = "192.168.12.2";
    std::string broker_host = "192.168.12.1";
    std::uint16_t broker_port = 3333;
    Team team = Team::kBlue;
    Role role = Role::kInfantry3;
    std::uint32_t robot_id = 0;  ///< 0 表示未选择，连接前必须显式选择。
};

/** 图传监听配置；官方默认 0.0.0.0:3334。 */
struct VideoSettings {
    std::string address = "0.0.0.0";
    std::uint16_t port = 3334;
    int index_base = 0;  ///< 工程兼容项 0/1，必须与实际发送端一致。
};

/** 自定义控制器串口配置；0x0311 固定 8N1、无流控。 */
struct SerialSettings {
    std::string port_name;               ///< 形如 "COM3"；空表示未选择。
    std::uint32_t baud_rate = 921600;    ///< 官方默认 921600。
    bool forwarding_enabled = false;     ///< 页面门控；离场即撤销，不持久化有效值。
};

/** 键鼠输入配置；频率 75 为官方基线，200 为联调选项。 */
struct InputSettings {
    double sensitivity = 1.0;   ///< 0.05–10 倍。
    bool invert_y = false;
    int frequency = 200;        ///< 75 或 200 Hz。
};

/** 本地偏好全集；由设置页修改并经 PreferenceStore 原子保存。 */
struct Preferences {
    SessionSettings session;
    VideoSettings video;
    SerialSettings serial;
    InputSettings input;
    UiSize ui_size = UiSize::kMedium;
    bool motion_enabled = false;
    bool full_screen = false;
    bool vertical_sync = true;   ///< 仅记录偏好，MFC 渲染路径不改变交换链。
    GameMode last_mode = GameMode::kNone;
};

/**
 * 文本格式偏好的读写。
 *
 * 文件为 UTF-8、LF 换行、`键=值` 行式格式（`#` 开头为注释），不含个人路径和凭证。
 * 读取失败或字段非法时整体回退默认值并给出错误，不使用部分有效数据；保存采用
 * 同目录临时文件 + MoveFileEx 原子替换，失败不破坏旧文件。
 */
class PreferenceStore final {
   public:
    /** 显式指定文件路径；空路径时使用 DefaultPath。 */
    explicit PreferenceStore(std::wstring path = std::wstring());

    /** 默认路径：%LOCALAPPDATA%\PIP\PIPClientMfc\settings.ini。 */
    static std::wstring DefaultPath();

    /**
     * 读取并校验全部字段。
     *
     * @param out 成功时写入完整偏好；文件不存在时写入默认值并返回 true。
     * @param error 失败原因（可为空）。
     */
    bool Load(Preferences* out, std::wstring* error);

    /** 原子写入全部字段；目录不存在时尝试创建。 */
    bool Save(const Preferences& preferences, std::wstring* error);

    const std::wstring& path() const { return path_; }

   private:
    std::wstring path_;
};

/** 把枚举转成配置文件里的稳定字符串；未知值返回空。 */
const char* ToKey(Team team);
const char* ToKey(Role role);
const char* ToKey(UiSize size);
const char* ToKey(GameMode mode);

/** 字符串解析；无法识别时保持调用方给出的默认值。 */
Team ParseTeam(const std::string& key, Team fallback);
Role ParseRole(const std::string& key, Role fallback);
UiSize ParseUiSize(const std::string& key, UiSize fallback);
GameMode ParseGameMode(const std::string& key, GameMode fallback);

}  // namespace pip
