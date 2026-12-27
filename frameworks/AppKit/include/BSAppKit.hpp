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
        : id_(std::move(id)), title_(std::move(title)), frame_(frame) {}
    virtual ~BSWindow() = default;

    const foundation::BSString& id() const noexcept { return id_; }
    const foundation::BSString& title() const noexcept { return title_; }
    BSRect& frame() noexcept { return frame_; }
    bool isVisible() const noexcept { return visible_; }
    void setVisible(bool v) noexcept { visible_ = v; }

    virtual void renderContent() = 0;

protected:
    foundation::BSString id_;
    foundation::BSString title_;
    BSRect frame_;
    bool visible_ = true;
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
