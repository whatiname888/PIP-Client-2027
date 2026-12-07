#pragma once

#include <afxwin.h>

#include <memory>
#include <string>
#include <vector>

#include "app/client_controller.h"
#include "ui/draw.h"

namespace pip {

/**
 * 客户端菜单浮层（Esc 打开）。
 *
 * 结构：全屏遮罩 + 居中面板；左侧导航（8 个分区），右侧内容区，底部操作条。
 * 文本编辑使用原生 CEdit（暗色 WM_CTLCOLOREDIT），其余按钮全部自绘并自行命中的，
 * 以保持与欢迎页一致的视觉语言。
 *
 * 线程约束：只在 UI 线程创建/显示/绘制；控制器调用全部为 UI 线程接口。
 */
class ClientMenu final : public CWnd {
   public:
    /** 左侧导航分区；顺序即显示顺序。 */
    enum class Panel {
        kPreparation = 0,
        kSession = 1,
        kVideo = 2,
        kSerial = 3,
        kInput = 4,
        kDisplay = 5,
        kDiagnostics = 6,
        kAbout = 7,
    };

    ClientMenu();
    ~ClientMenu() override;

    /** frame 为命令接收窗口（主框架），不转移所有权。 */
    bool Create(CWnd* parent, ClientController* controller, CWnd* frame);

    /** 显示并切换到指定分区。 */
    void Show(Panel panel);

    /** 隐藏并销毁编辑控件，释放键盘焦点。 */
    void Hide();

    /** 数据变化后重建内容并重绘。 */
    void Refresh();

   protected:
    afx_msg void OnPaint();
    afx_msg BOOL OnEraseBkgnd(CDC* dc);
    afx_msg void OnSize(UINT type, int width, int height);
    afx_msg void OnLButtonDown(UINT flags, CPoint point);
    afx_msg void OnMouseMove(UINT flags, CPoint point);
    afx_msg void OnKeyDown(UINT character, UINT repeat, UINT flags);
    afx_msg HBRUSH OnCtlColor(CDC* dc, CWnd* window, UINT control_color);
    DECLARE_MESSAGE_MAP()

   private:
    /** 一个可编辑文本字段；edit 由本对象创建并销毁。 */
    struct Field {
        std::wstring label;
        std::wstring value;
        CRect label_rect;
        CRect edit_rect;
        std::unique_ptr<CEdit> edit;
        std::wstring key;  ///< 写回偏好时使用：local/broker/port/video_address/...
    };

    /** 自绘按钮；action 为稳定的动作编号。 */
    struct Button {
        CRect rect;
        std::wstring label;
        bool primary = false;
        bool enabled = true;
        int action = 0;
    };

    /** 动作编号；与按钮绘制顺序解耦，便于命中后直接分派。 */
    enum Action {
        kNone = 0,
        kTeamRed,
        kTeamBlue,
        kRoleFirst,  // +0..7
        kApplyAndConnect = 100,
        kDisconnect,
        kSaveFields = 102,
        kStartVideo,
        kStopVideo,
        kOpenSerial,
        kCloseSerial,
        kInputOn,
        kInputOff,
        kUiSmall,
        kUiMedium,
        kUiLarge,
        kToggleFullScreen,
        kOpenLogs,
        kReturnWelcome,
        kCloseMenu,
        kQuickConnect,
    };

    void Rebuild();
    void Layout();
    void DestroyEdits();
    void BuildFields();
    void PaintBackdrop(Gdiplus::Graphics& graphics, const CRect& client);
    void PaintPanel(Gdiplus::Graphics& graphics);
    void PaintHeader(Gdiplus::Graphics& graphics);
    void PaintNav(Gdiplus::Graphics& graphics);
    void PaintContent(Gdiplus::Graphics& graphics);
    void PaintFooter(Gdiplus::Graphics& graphics);
    void PaintButton(Gdiplus::Graphics& graphics, const Button& button, bool hovered);
    void PaintChipRow(Gdiplus::Graphics& graphics, float x, float y, float width,
                      const std::vector<std::pair<std::wstring, bool>>& chips, int action_base);
    int HitButton(CPoint point) const;
    int HitNav(CPoint point) const;
    void Invoke(int action);
    void ApplyFields(bool connect_after);
    void CollectFields();
    std::wstring PanelTitle(Panel panel) const;
    std::vector<std::pair<std::wstring, std::wstring>> PanelStatus() const;

    ClientController* controller_ = nullptr;
    CWnd* frame_ = nullptr;
    Panel panel_ = Panel::kSession;

    CRect client_rect_;
    CRect panel_rect_;
    CRect header_rect_;
    CRect nav_rect_;
    CRect content_rect_;
    CRect footer_rect_;
    std::vector<CRect> nav_rects_;
    std::vector<Field> fields_;
    std::vector<Button> buttons_;
    /** 身份芯片与阵营芯片的绘制矩形；命中测试直接遍历。 */
    struct Chip {
        CRect rect;
        int action = 0;
        bool selected = false;
    };
    std::vector<Chip> chips_;
    int hover_action_ = kNone;
    int hover_nav_ = -1;
    CBrush edit_brush_;
    UINT dpi_ = 96;
};

}  // namespace pip
