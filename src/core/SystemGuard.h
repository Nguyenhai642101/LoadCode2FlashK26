#pragma once

class SleepPreventGuard {
public:
    explicit SleepPreventGuard(bool acquireImmediately = true);
    ~SleepPreventGuard();

    SleepPreventGuard(const SleepPreventGuard &) = delete;
    SleepPreventGuard &operator=(const SleepPreventGuard &) = delete;

    bool acquire();
    void release();
    bool isActive() const { return m_active; }

private:
    bool m_active = false;
};
