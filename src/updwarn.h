#pragma once

#include "ui.h"

#include <functional>

class UpdateWarning : public ui::Window {
public:
    void open(HWND owner, std::function<void(bool)> done);
    bool isOpen() const { return hwnd && IsWindowVisible(hwnd); }

protected:
    void frame() override;
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override;

private:
    void finish(bool allow);
    static constexpr int kRows = 4;
    bool ok_[kRows] = {};
    HWND owner_ = nullptr;
    std::function<void(bool)> done_;
};
