#include "manager_font_builder.h"

namespace sfh::launcher {
namespace {

constexpr FontProfileSpec kFontProfiles[]{
    {L"Baskerville", L"正文 · 标准", L"正文与对话", true, false, false},
    {L"Baskerville-Bold", L"正文 · 粗体", L"加粗强调", true, false, false},
    {L"Baskerville-BoldItalic", L"正文 · 粗斜体", L"战斗提示与粗斜强调", true, false, false},
    {L"Baskerville-Italic", L"选项 · 斜体", L"内嵌斜体与底部选项", false, true, false},
    {L"Helvetica", L"界面 · 标准", L"菜单与提示文字", false, false, true},
    {L"Helvetica-Bold", L"界面 · 粗体", L"界面标题与按钮", false, false, true},
    {L"Helvetica-Oblique", L"界面 · 斜体", L"界面辅助斜体", false, false, true},
    {L"Journal", L"笔记", L"背包与笔记手写体", false, false, false},
    {L"ShangriLaNF", L"装饰标题", L"大标题与法术书花体", false, false, false},
};

}

std::span<const FontProfileSpec> FontProfileCatalog() noexcept {
    return kFontProfiles;
}

}
