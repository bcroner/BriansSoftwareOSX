// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include "BSFoundation.hpp"

namespace bosx::appkit {

struct BSRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 640.0f;
    float height = 420.0f;
};

class BSWindow {
public:
    BSWindow(foundation::BSString id, foundation::BSString title, BSRect frame)
        : id_(std::move(id)), title_(std::move(title)), frame_(frame), savedFrame_(frame) {}
    virtual ~BSWindow() = default;

    const foundation::BSString& id() const noexcept { return id_; }
    const foundation::BSString& title() const noexcept { return title_; }
    BSRect& frame() noexcept { return frame_; }
    const BSRect& savedFrame() const noexcept { return savedFrame_; }
    void setSavedFrame(BSRect r) noexcept { savedFrame_ = r; }

    bool isVisible() const noexcept { return visible_; }
    void setVisible(bool v) noexcept {
        visible_ = v;
        if (v) minimized_ = false;
    }

    bool isMinimized() const noexcept { return minimized_; }
    void setMinimized(bool m) noexcept { minimized_ = m; }

    bool isZoomed() const noexcept { return zoomed_; }
    void setZoomed(bool z) noexcept { zoomed_ = z; }

    // Set when frame() was changed in code and the on-screen window has to follow it.
    bool isFrameDirty() const noexcept { return frameDirty_; }
    void setFrameDirty(bool d) noexcept { frameDirty_ = d; }

    virtual void renderContent() = 0;

protected:
    foundation::BSString id_;
    foundation::BSString title_;
    BSRect frame_;
    BSRect savedFrame_;
    bool visible_ = true;
    bool minimized_ = false;
    bool zoomed_ = false;
    bool frameDirty_ = false;
};

class BSApplication {
public:
    static BSApplication& shared() {
        static BSApplication instance;
        return instance;
    }

    foundation::BSRunLoop& mainRunLoop() noexcept { return runLoop_; }
    void setActiveAppName(foundation::BSString name) { activeApp_ = std::move(name); }
    const foundation::BSString& activeAppName() const noexcept { return activeApp_; }

private:
    BSApplication() : activeApp_("Finder") {}
    foundation::BSRunLoop runLoop_;
    foundation::BSString activeApp_;
};

} // namespace bosx::appkit
