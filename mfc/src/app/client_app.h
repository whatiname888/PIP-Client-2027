#pragma once

#include <afxwin.h>

#include <memory>

#include "ui/main_frame.h"

/**
 * MFC 应用对象。
 *
 * 职责：初始化公共控件、GDI+ 与日志，创建主框架窗口；退出时按“窗口 → GDI+ → 日志”
 * 顺序释放。业务逻辑不在本类，避免把应用生命周期与界面状态混在一起。
 */
class CPIPClientApp final : public CWinApp {
   public:
    BOOL InitInstance() override;
    int ExitInstance() override;

   private:
    std::unique_ptr<pip::MainFrame> frame_;
    ULONG_PTR gdiplus_token_ = 0;  ///< GdiplusStartup 返回的令牌，0 表示未初始化。
};
