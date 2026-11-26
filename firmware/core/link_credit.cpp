/*
 * Credit-based flow control; see link_credit.hpp.
 */
#include "link_credit.hpp"

#include <limits>

namespace c5::link {

void TxCredit::grant(uint32_t n)
{
    const uint32_t room = std::numeric_limits<uint32_t>::max() - avail_;
    avail_ = n > room ? std::numeric_limits<uint32_t>::max() : avail_ + n;
}

uint32_t TxCredit::allowed(uint32_t want) const
{
    return want < avail_ ? want : avail_;
}

void TxCredit::spend(uint32_t n)
{
    avail_ -= n <= avail_ ? n : avail_;
}

uint32_t RxCredit::start(uint32_t window)
{
    window_ = window;
    outstanding_ = window;
    buffered_ = 0;
    return window;
}

bool RxCredit::receive(uint32_t n)
{
    if (n > outstanding_) {
        return false;
    }
    outstanding_ -= n;
    buffered_ += n;
    return true;
}

uint32_t RxCredit::consumed(uint32_t n)
{
    if (n > buffered_) {
        n = buffered_;
    }
    buffered_ -= n;
    const uint32_t grant = returned();
    if (grant == 0 || grant < window_ / 4) {
        return 0;
    }
    outstanding_ += grant;
    return grant;
}

}  // namespace c5::link
