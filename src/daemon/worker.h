// SPDX-License-Identifier: GPL-3.0-or-later
// One background thread for everything that blocks (bridge REST calls, the DTLS handshake). Jobs run in order
// on the thread; each job's "done" function runs afterwards on the main loop (through an eventfd that the
// main sd-event loop watches). The thread is only created with the first job and sleeps on a condition
// variable otherwise: it costs nothing while idle.
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <sys/eventfd.h>
#include <unistd.h>

class Worker {
public:
    Worker() : m_efd(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}
    ~Worker() {
        {
            std::lock_guard<std::mutex> l(m_mx);
            m_quit = true;
        }
        m_cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
        ::close(m_efd);
    }
    int fd() const { return m_efd; }

    void post(std::function<void()> job, std::function<void()> done = {}) {
        {
            std::lock_guard<std::mutex> l(m_mx);
            m_jobs.push_back({std::move(job), std::move(done)});
            ++m_pending;
            if (!m_thread.joinable()) m_thread = std::thread([this] { loop(); });
        }
        m_cv.notify_one();
    }

    // main loop: call when fd() is readable; runs the finished jobs' done() functions
    void dispatch() {
        uint64_t v;
        (void)!::read(m_efd, &v, sizeof v);
        std::deque<std::function<void()>> ready;
        {
            std::lock_guard<std::mutex> l(m_mx);
            ready.swap(m_done);
        }
        for (auto &f : ready) if (f) f();
    }

    bool busy() const {
        std::lock_guard<std::mutex> l(m_mx);
        return m_pending > 0;
    }

    // before exit: wait (at most ms) for queued jobs, e.g. "switch streaming off, restore the lamps"
    void drain(int ms) {
        std::unique_lock<std::mutex> l(m_mx);
        m_cvIdle.wait_for(l, std::chrono::milliseconds(ms), [this] { return m_pending == 0; });
    }

private:
    struct Job { std::function<void()> run, done; };
    void loop() {
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> l(m_mx);
                m_cv.wait(l, [this] { return m_quit || !m_jobs.empty(); });
                if (m_jobs.empty()) return;   // quit and nothing left
                j = std::move(m_jobs.front());
                m_jobs.pop_front();
            }
            if (j.run) j.run();
            {
                std::lock_guard<std::mutex> l(m_mx);
                --m_pending;
                if (j.done) m_done.push_back(std::move(j.done));
            }
            m_cvIdle.notify_all();
            const uint64_t one = 1;
            (void)!::write(m_efd, &one, sizeof one);
        }
    }

    int m_efd;
    mutable std::mutex m_mx;
    std::condition_variable m_cv, m_cvIdle;
    std::deque<Job> m_jobs;
    std::deque<std::function<void()>> m_done;
    std::thread m_thread;
    int m_pending = 0;
    bool m_quit = false;
};
