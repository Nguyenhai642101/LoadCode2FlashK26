#include "SystemGuard.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

SleepPreventGuard::SleepPreventGuard(bool acquireImmediately)
{
    if (acquireImmediately) {
        acquire();
    }
}

SleepPreventGuard::~SleepPreventGuard()
{
    release();
}

bool SleepPreventGuard::acquire()
{
    if (m_active) {
        return true;
    }
#ifdef _WIN32
    const EXECUTION_STATE prev = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    m_active = (prev != 0);
    return m_active;
#else
    m_active = true;
    return true;
#endif
}

void SleepPreventGuard::release()
{
    if (!m_active) {
        return;
    }
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#endif
    m_active = false;
}
