/*
 * Credit-based flow control for one connection of the USB protocol.
 *
 * The receiver grants bytes; the sender never sends more than it was granted. The
 * receiver grants again once data has left its buffer. Each side keeps a TxCredit for its
 * own data and an RxCredit for the other side's.
 */
#pragma once
#include <cstdint>

namespace c5::link {

class TxCredit {
public:
    void grant(uint32_t n);                     // a grant arrived from the receiver
    uint32_t allowed(uint32_t want) const;      // how many of want bytes may go out now
    void spend(uint32_t n);                     // n bytes went out, n <= allowed()
    uint32_t available() const { return avail_; }

private:
    uint32_t avail_ = 0;
};

class RxCredit {
public:
    // Set up for a window; returns the first grant to send (the whole window).
    uint32_t start(uint32_t window);
    // n bytes arrived. False if they exceed the grant: a protocol violation.
    bool receive(uint32_t n);
    // n buffered bytes were passed on. Returns the grant to send now, or 0 to wait until a
    // quarter of the window has been passed on.
    uint32_t consumed(uint32_t n);
    // Change the window. Later grants fill up to it; a smaller one takes effect as the
    // bytes granted before come back.
    void set_window(uint32_t window) { window_ = window; }

    uint32_t window() const { return window_; }
    uint32_t outstanding() const { return outstanding_; }   // granted, not yet received
    uint32_t buffered() const { return buffered_; }         // received, not passed on
    // Room in the window not granted yet: passed on, not granted back.
    uint32_t returned() const
    {
        const uint32_t used = outstanding_ + buffered_;
        return window_ > used ? window_ - used : 0;
    }

private:
    uint32_t window_ = 0;
    uint32_t outstanding_ = 0;
    uint32_t buffered_ = 0;
};

}  // namespace c5::link
