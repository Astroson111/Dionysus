#pragma once
#include "AppBase.h"
#include <M5Unified.h>

static const int APP_MAX = 8;

class AppManager {
public:
    void registerApp(AppBase* app) {
        if (_count < APP_MAX) _apps[_count++] = app;
    }

    void begin(int startIdx = 0) {
        _idx = startIdx;
        if (_count > 0) _apps[_idx]->init();
    }

    void switchTo(int idx) {
        if (idx < 0 || idx >= _count) return;
        _apps[_idx]->exit();
        _idx = idx;
        _apps[_idx]->init();
    }

    void update() { if (_count > 0) _apps[_idx]->update(); }
    void draw()   { if (_count > 0) _apps[_idx]->draw(); }

    int      activeIndex() const { return _idx; }
    int      count()       const { return _count; }

    // ── Visible subset ───────────────────────────────────────────────────────
    // Feature-gated apps stay registered (so indices never shift under NVS or a
    // saved boot target) but drop out of the drawer. The menu walks the visible
    // list; switchTo() still takes a real index, which visibleIndex() returns.
    int visibleCount() const {
        int n = 0;
        for (int i = 0; i < _count; i++) if (!_apps[i]->hidden()) n++;
        return n;
    }
    int visibleIndex(int nth) const {
        for (int i = 0; i < _count; i++) {
            if (_apps[i]->hidden()) continue;
            if (nth-- == 0) return i;
        }
        return -1;
    }
    AppBase* app(int i)    const { return (i >= 0 && i < _count) ? _apps[i] : nullptr; }
    AppBase* active()      const { return _count > 0 ? _apps[_idx] : nullptr; }

private:
    AppBase* _apps[APP_MAX] = {};
    int _count = 0;
    int _idx   = 0;
};
