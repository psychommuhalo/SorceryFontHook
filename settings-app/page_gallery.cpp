#include "manager_ui_layout.h"
#include "ui_layout_rects.h"

namespace sfh::launcher {

HitId ui_layout::HitGallery(float bx, float by) noexcept {
    if (bx < kSpineX) return kMonsterLeft.contains(bx, by) ? HitId::p2_monster_left : HitId::none;
    return kMonsterRight.contains(bx - kSpineX, by) ? HitId::p2_monster_right : HitId::none;
}

ID2D1Bitmap* GalleryPageBitmap(const SpellbookApp& app, bool right) noexcept {
    auto* monster = right ? app.bmp_mon_gal_r.Get() : app.bmp_mon_gal_l.Get();
    if (monster) return monster;
    if (app.curl.riffle_active) {
        if (auto* spell = app.bmp_spell_pages[right ? 1 : 0].Get()) return spell;
    }
    return right ? app.bmp_leaf_right.Get() : nullptr;
}

}  // namespace sfh::launcher
