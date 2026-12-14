#pragma once

// Single-owner state for a reusable Vulkan submission fence. The fence starts
// signaled, and is reset only immediately before queue submission. A failed
// submit is treated as ambiguous: never wait on its possibly unsignaled fence
// or release resources it may reference. Only a successful wait certifies a
// successful submission's completion. This does not own resources or recover.
class SubmitFenceState {
public:
    enum class State { Ready, Pending, Uncertain };
    State state() const { return state_; }
    bool ready() const { return state_ == State::Ready; }
    bool submitted(bool success) {
        if (state_ != State::Ready || !success) { state_ = State::Uncertain; return false; }
        state_ = State::Pending;
        return true;
    }
    template<class Wait> bool retire(Wait wait) {
        if (state_ == State::Ready) return true;
        if (state_ == State::Uncertain) return false;
        if (!wait()) { state_ = State::Uncertain; return false; }
        state_ = State::Ready;
        return true;
    }
private:
    State state_ = State::Ready;
};
