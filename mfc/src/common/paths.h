#pragma once

#include <string>

namespace pip {

/**
 * 应用运行期路径。
 *
 * 全部路径由系统环境变量或可执行文件位置推导，不依赖当前工作目录，也不写入
 * 开发机绝对路径。目录不存在时由调用方按需创建。
 */
namespace paths {

/** %LOCALAPPDATA%\PIP\PIPClientMfc；环境变量缺失时退回当前目录下的 PIPClientMfc。 */
std::wstring AppDataDirectory();

/** 日志目录：AppDataDirectory()\logs。 */
std::wstring LogDirectory();

/** 偏好文件：AppDataDirectory()\settings.ini。 */
std::wstring SettingsPath();

/** 可执行文件所在目录。 */
std::wstring ExecutableDirectory();

/** 运行期资源目录：ExecutableDirectory()\assets。 */
std::wstring AssetsDirectory();

/** 运行期资源路径：AssetsDirectory()\file_name。 */
std::wstring AssetPath(const std::wstring& file_name);

}  // namespace paths
}  // namespace pip
