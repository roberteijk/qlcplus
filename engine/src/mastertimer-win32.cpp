/*
  Q Light Controller Plus
  mastertimer-win32.cpp

  Copyright (C) Heikki Junnila
                Massimo Callegari

  Licensed under the Apache License, Version 2.0 (the "License");
  you may not use this file except in compliance with the License.
  You may obtain a copy of the License at

      http://www.apache.org/licenses/LICENSE-2.0.txt

  Unless required by applicable law or agreed to in writing, software
  distributed under the License is distributed on an "AS IS" BASIS,
  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  See the License for the specific language governing permissions and
  limitations under the License.
*/

// Let's assume we have at least W2K (http://msdn.microsoft.com/en-us/library/Aa383745)
#ifndef _WIN32_WINNT
  #define _WIN32_WINNT 0x05000000
  #define _WIN32_WINDOWS 0x05000000
  #define WINVER 0x05000000
#endif

#include <QDebug>

#include "mastertimer-win32.h"
#include "mastertimer.h"
#include "qlcmacros.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/****************************************************************************
 * MasterTimerPrivate
 ****************************************************************************/

MasterTimerPrivate::MasterTimerPrivate(MasterTimer* masterTimer)
    : m_masterTimer(masterTimer)
    , m_systemTimerResolution(0)
    , m_run(false)
{
    Q_ASSERT(masterTimer != NULL);
}

MasterTimerPrivate::~MasterTimerPrivate()
{
    stop();
}

void MasterTimerPrivate::start()
{
    if (m_run == true)
        return;

    /* Ask Windows for its finest timer resolution (normally 1 ms) */
    TIMECAPS ptc;
    if (timeGetDevCaps(&ptc, sizeof(TIMECAPS)) == TIMERR_NOERROR)
    {
        m_systemTimerResolution = MIN(MAX(ptc.wPeriodMin, 1u), ptc.wPeriodMax);
        if (timeBeginPeriod(m_systemTimerResolution) != TIMERR_NOERROR)
        {
            qWarning() << Q_FUNC_INFO << "Unable to adjust system timer resolution.";
            m_systemTimerResolution = 0;
        }
    }
    else
    {
        qWarning() << Q_FUNC_INFO << "Unable to query system timer resolution.";
    }

    m_run = true;
    m_thread = std::thread(&MasterTimerPrivate::run, this);
}

void MasterTimerPrivate::stop()
{
    if (m_run == false)
        return;

    m_run = false;
    if (m_thread.joinable())
        m_thread.join();

    if (m_systemTimerResolution != 0)
        timeEndPeriod(m_systemTimerResolution);
    m_systemTimerResolution = 0;
}

bool MasterTimerPrivate::isRunning() const
{
    return m_run;
}

void MasterTimerPrivate::timerTick()
{
    m_masterTimer->timerTick();
}

void MasterTimerPrivate::run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    /* High-resolution waitable timer (Windows 10 1803 and later), with a
     * fallback to a normal waitable timer on older systems */
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer == NULL)
        timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);

    LARGE_INTEGER frequency;
    LARGE_INTEGER now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);

    const LONGLONG tickCounts = frequency.QuadPart * LONGLONG(m_masterTimer->tick()) / 1000;
    LONGLONG nextTick = now.QuadPart + tickCounts;

    while (m_run)
    {
        /* Sleep until the absolute deadline of the next tick */
        QueryPerformanceCounter(&now);
        const LONGLONG remaining = nextTick - now.QuadPart;
        if (remaining > 0)
        {
            if (timer != NULL)
            {
                LARGE_INTEGER due;
                due.QuadPart = -((remaining * 10000000LL) / frequency.QuadPart); // relative, 100 ns units
                if (due.QuadPart == 0)
                    due.QuadPart = -1;
                if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE))
                    WaitForSingleObject(timer, INFINITE);
                else
                    Sleep(DWORD((remaining * 1000) / frequency.QuadPart));
            }
            else
            {
                Sleep(DWORD((remaining * 1000) / frequency.QuadPart));
            }
        }

        if (m_run == false)
            break;

        m_masterTimer->timerTick();

        /* Keep a fixed grid of deadlines. If we fell more than one tick
         * behind, don't fire a burst of catch-up ticks: restart the grid. */
        nextTick += tickCounts;
        QueryPerformanceCounter(&now);
        if (now.QuadPart - nextTick > tickCounts)
            nextTick = now.QuadPart + tickCounts;
    }

    if (timer != NULL)
        CloseHandle(timer);
}
