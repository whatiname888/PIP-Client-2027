#pragma once

#include <windows.h>

namespace pip::ui {

/**
 * 视图与主框架之间的命令 ID。
 *
 * 子窗口不直接持有 MainFrame 指针，避免循环依赖；统一 PostMessage(WM_COMMAND) 通知，
 * 由 MainFrame 的消息映射处理。打开菜单的 8 个面板各有独立命令 ID，方便用
 * ON_COMMAND_RANGE 一次覆盖。
 */
inline constexpr UINT kCmdEnterArena = 0x8100;       ///< 进入比赛页。
inline constexpr UINT kCmdReturnWelcome = 0x8101;    ///< 返回欢迎页。
inline constexpr UINT kCmdOpenMenuBase = 0x8110;     ///< 打开客户端菜单；+面板编号。
inline constexpr UINT kCmdCloseMenu = 0x8120;        ///< 关闭客户端菜单。
inline constexpr UINT kCmdToggleFullScreen = 0x8121;  ///< 切换全屏。
inline constexpr UINT kCmdRefresh = 0x8122;          ///< 请求主框架刷新当前页。

/** 客户端菜单面板编号，与 ClientMenu::Panel 保持一致。 */
inline constexpr int kPanelPreparation = 0;
inline constexpr int kPanelSession = 1;
inline constexpr int kPanelVideo = 2;
inline constexpr int kPanelSerial = 3;
inline constexpr int kPanelInput = 4;
inline constexpr int kPanelDisplay = 5;
inline constexpr int kPanelDiagnostics = 6;
inline constexpr int kPanelAbout = 7;

}  // namespace pip::ui
