#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_font_builder_ui.h"

#include "manager_font_builder.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace sfh::launcher {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kBrowse = 100;
constexpr int kScopeBody = 101;
constexpr int kScopeChoices = 102;
constexpr int kScopeAll = 103;
constexpr int kAdvanced = 104;
constexpr int kBitmap = 105;
constexpr UINT_PTR kProgressTimer = 1;

struct DialogTemplate {
    DLGTEMPLATE dialog{WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT,
                       0, 0, 0, 0, 264, 214};
    WORD menu{};
    WORD window_class{};
    wchar_t title[6] = L"自定义构字";
    WORD point_size{9};
    wchar_t font[9] = L"Segoe UI";
};

bool PickFont(HWND owner, std::filesystem::path& selected) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filter{L"字体文件 (*.ttf; *.otf)", L"*.ttf;*.otf"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetTitle(L"选择源字体");
    DWORD options{};
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (FAILED(dialog->Show(owner))) return false;
    ComPtr<IShellItem> item;
    PWSTR path{};
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) {
        return false;
    }
    const std::filesystem::path candidate(path);
    CoTaskMemFree(path);
    auto extension = candidate.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (extension != L".ttf" && extension != L".otf") {
        MessageBoxW(owner, L"请选择 .ttf 或 .otf 字体文件。", L"自定义构字", MB_OK | MB_ICONWARNING);
        return false;
    }
    selected = candidate;
    return true;
}

class FontBuilderDialog {
public:
    FontBuilderDialog(const std::filesystem::path& game_root, const std::wstring& mirror_url)
        : game_root_(game_root), mirror_url_(mirror_url) {}

    ~FontBuilderDialog() {
        if (worker_.joinable()) {
            cancel_.store(true);
            worker_.join();
        }
    }

    static INT_PTR CALLBACK Proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_INITDIALOG) {
            auto* dialog = reinterpret_cast<FontBuilderDialog*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, lp);
            dialog->Init(window);
            return FALSE;
        }
        auto* dialog = reinterpret_cast<FontBuilderDialog*>(GetWindowLongPtrW(window, DWLP_USER));
        if (!dialog) return FALSE;
        switch (message) {
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED) return dialog->Command(LOWORD(wp));
            break;
        case WM_TIMER:
            if (wp == kProgressTimer) {
                dialog->UpdateProgress();
                return TRUE;
            }
            break;
        case WM_CLOSE:
            dialog->Cancel(true);
            return TRUE;
        }
        return FALSE;
    }

private:
    HWND AddControl(const wchar_t* type, const wchar_t* text, DWORD style, int id,
                    int x, int y, int width, int height, DWORD ex_style = 0) const {
        RECT rect{x, y, x + width, y + height};
        MapDialogRect(window_, &rect);
        const HWND control = CreateWindowExW(ex_style, type, text, WS_CHILD | style,
            rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
            window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT, SendMessageW(window_, WM_GETFONT, 0, 0), FALSE);
        return control;
    }

    void Init(HWND window) {
        window_ = window;
        AddControl(L"STATIC", L"源字体文件", WS_VISIBLE, -1, 12, 11, 240, 9);
        font_path_ = AddControl(L"EDIT", L"", WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL,
                                -1, 12, 24, 169, 14, WS_EX_CLIENTEDGE);
        const HWND browse = AddControl(L"BUTTON", L"浏览 .ttf / .otf…", WS_VISIBLE | WS_TABSTOP,
                                       kBrowse, 187, 23, 65, 16);

        AddControl(L"STATIC", L"应用范围", WS_VISIBLE, -1, 12, 51, 240, 9);
        AddControl(L"BUTTON", L"故事正文（3 套，推荐）", WS_VISIBLE | WS_GROUP | WS_TABSTOP | BS_AUTORADIOBUTTON,
                   kScopeBody, 12, 64, 240, 13);
        AddControl(L"BUTTON", L"正文与选项（4 套）", WS_VISIBLE | BS_AUTORADIOBUTTON, kScopeChoices, 12, 79, 240, 13);
        AddControl(L"BUTTON", L"全部 9 套字体", WS_VISIBLE | BS_AUTORADIOBUTTON, kScopeAll, 12, 94, 240, 13);
        CheckRadioButton(window_, kScopeBody, kScopeAll, kScopeBody);

        AddControl(L"BUTTON", L"高级选项 ▸", WS_VISIBLE | WS_GROUP | WS_TABSTOP, kAdvanced, 12, 116, 104, 15);
        AddControl(L"BUTTON", L"改用位图构字（兼容旧显卡）", WS_TABSTOP | BS_AUTOCHECKBOX, kBitmap, 12, 133, 240, 13);
        status_ = AddControl(L"STATIC", L"", WS_VISIBLE | SS_NOPREFIX, -1, 12, 151, 240, 19);
        progress_ = AddControl(PROGRESS_CLASSW, L"", WS_VISIBLE, -1, 12, 174, 240, 8);
        SendMessageW(progress_, PBM_SETRANGE32, 0, 100);
        AddControl(L"BUTTON", L"开始构建", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, 134, 190, 56, 15);
        AddControl(L"BUTTON", L"关闭", WS_VISIBLE | WS_TABSTOP, IDCANCEL, 196, 190, 56, 15);
        EnableWindow(GetDlgItem(window_, IDOK), FALSE);
        SetFocus(browse);
    }

    INT_PTR Command(int id) {
        switch (id) {
        case kBrowse:
            if (PickFont(window_, font_)) {
                SetWindowTextW(font_path_, font_.c_str());
                EnableWindow(GetDlgItem(window_, IDOK), TRUE);
            }
            return TRUE;
        case kAdvanced: {
            advanced_ = !advanced_;
            const bool bitmap_selected = IsDlgButtonChecked(window_, kBitmap) == BST_CHECKED;
            const auto* label = bitmap_selected ? L"高级选项（位图） ▸" : L"高级选项 ▸";
            SetDlgItemTextW(window_, kAdvanced, advanced_ ? L"高级选项 ▾" : label);
            ShowWindow(GetDlgItem(window_, kBitmap), advanced_ ? SW_SHOW : SW_HIDE);
            return TRUE;
        }
        case IDOK:
            if (!worker_.joinable() && !font_.empty()) Start();
            return TRUE;
        case IDCANCEL:
            Cancel(false);
            return TRUE;
        }
        return FALSE;
    }

    void SetRunning(bool running) const {
        for (const int id : {kBrowse, kScopeBody, kScopeChoices, kScopeAll, kAdvanced, kBitmap, IDOK}) {
            EnableWindow(GetDlgItem(window_, id), !running);
        }
        EnableWindow(GetDlgItem(window_, IDCANCEL), TRUE);
        SetDlgItemTextW(window_, IDCANCEL, running ? L"取消" : L"关闭");
        SetFocus(GetDlgItem(window_, running ? IDCANCEL : IDOK));
    }

    void Start() {
        constexpr wchar_t body_profiles[] = L"Baskerville,Baskerville-Bold,Baskerville-BoldItalic";
        constexpr wchar_t choice_profiles[] = L"Baskerville,Baskerville-Bold,Baskerville-BoldItalic,Baskerville-Italic";
        const std::wstring profiles = IsDlgButtonChecked(window_, kScopeAll) == BST_CHECKED ? L"all" :
            IsDlgButtonChecked(window_, kScopeChoices) == BST_CHECKED ? choice_profiles : body_profiles;
        bitmap_ = IsDlgButtonChecked(window_, kBitmap) == BST_CHECKED;
        cancel_.store(false);
        done_.store(false);
        error_.clear();
        pending_percent_ = 0;
        pending_message_.clear();
        SendMessageW(progress_, PBM_SETPOS, 0, 0);
        SetWindowTextW(status_, L"正在准备构字工具…");
        SetRunning(true);
        if (!SetTimer(window_, kProgressTimer, 50, nullptr)) {
            SetRunning(false);
            SetWindowTextW(status_, L"无法跟踪构字进度。");
            return;
        }
        try {
            worker_ = std::thread([this, profiles] {
                try {
                    ok_ = RunFontBuilder(game_root_, mirror_url_, font_, profiles, bitmap_, cancel_,
                        [this](int percent, const std::wstring& message) {
                            const std::lock_guard lock(progress_mutex_);
                            pending_percent_ = std::clamp(percent, 0, 100);
                            pending_message_ = message;
                        }, error_);
                } catch (...) {
                    ok_ = false;
                    error_ = L"构字工具运行失败。";
                }
                done_.store(true);
            });
        } catch (const std::system_error&) {
            KillTimer(window_, kProgressTimer);
            SetRunning(false);
            SetWindowTextW(status_, L"无法启动构字任务。");
        }
    }

    void Cancel(bool close) {
        if (!worker_.joinable()) {
            EndDialog(window_, IDCANCEL);
            return;
        }
        close_when_done_ |= close;
        cancel_.store(true);
        EnableWindow(GetDlgItem(window_, IDCANCEL), FALSE);
        SetWindowTextW(status_, L"正在取消…");
    }

    void UpdateProgress() {
        if (!worker_.joinable()) return;
        if (done_.load()) {
            KillTimer(window_, kProgressTimer);
            worker_.join();
            if (close_when_done_) {
                EndDialog(window_, IDCANCEL);
                return;
            }
            SetRunning(false);
            if (ok_) {
                SendMessageW(progress_, PBM_SETPOS, 100, 0);
                SetWindowTextW(status_, bitmap_ ? L"位图字库已安装。可在设置页切换至位图渲染。" : L"高清字库已安装。");
            } else if (cancel_.load()) {
                SetWindowTextW(status_, L"已取消构字。");
            } else {
                SetWindowTextW(status_, L"构字失败。");
                if (!error_.empty()) MessageBoxW(window_, error_.c_str(), L"构字失败", MB_OK | MB_ICONERROR);
            }
            return;
        }
        if (cancel_.load()) return;
        int percent{};
        std::wstring message;
        {
            const std::lock_guard lock(progress_mutex_);
            percent = pending_percent_;
            message = std::exchange(pending_message_, {});
        }
        SendMessageW(progress_, PBM_SETPOS, percent, 0);
        if (!message.empty()) SetWindowTextW(status_, message.c_str());
    }

    const std::filesystem::path game_root_;
    const std::wstring mirror_url_;
    std::filesystem::path font_;
    HWND window_{};
    HWND font_path_{};
    HWND status_{};
    HWND progress_{};
    bool advanced_{};
    bool bitmap_{};
    bool close_when_done_{};
    std::thread worker_;
    std::atomic_bool cancel_{};
    std::atomic_bool done_{};
    bool ok_{};
    std::wstring error_;
    std::mutex progress_mutex_;
    int pending_percent_{};
    std::wstring pending_message_;
};

}  // namespace

void ShowFontBuilderDialog(HWND owner, const std::filesystem::path& game_root, const std::wstring& mirror_url) {
    const INITCOMMONCONTROLSEX classes{sizeof(classes), ICC_PROGRESS_CLASS};
    INT_PTR result = -1;
    if (InitCommonControlsEx(&classes)) {
        // Win32 reads the template at a DWORD-aligned address, with WORD-aligned fields.
        alignas(DWORD) const DialogTemplate layout;
        FontBuilderDialog dialog(game_root, mirror_url);
        result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, FontBuilderDialog::Proc,
                                         reinterpret_cast<LPARAM>(&dialog));
    }
    if (result == -1) MessageBoxW(owner, L"无法打开构字窗口。", L"自定义构字", MB_OK | MB_ICONERROR);
}

}  // namespace sfh::launcher
