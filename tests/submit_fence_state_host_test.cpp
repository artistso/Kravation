#include "core/submit_fence_state.h"
#include <cassert>
#include <iostream>

int main() {
    using State = SubmitFenceState::State;
    int calls = 0;
    auto ok = [&] { ++calls; return true; };
    auto fail = [&] { ++calls; return false; };
    SubmitFenceState state;
    assert(state.ready() && state.retire(fail) && calls == 0); // no pending work
    assert(state.submitted(true) && state.state() == State::Pending);
    assert(state.retire(ok) && state.ready() && calls == 1);
    assert(state.submitted(true) && !state.retire(fail) && calls == 2);
    assert(state.state() == State::Uncertain && !state.retire(ok) && calls == 2);
    assert(!state.submitted(true) && state.state() == State::Uncertain);
    SubmitFenceState failedSubmit;
    assert(!failedSubmit.submitted(false));
    assert(!failedSubmit.retire(ok) && calls == 2); // never wait on a reset, unsubmitted fence
    SubmitFenceState doubleSubmit;
    assert(doubleSubmit.submitted(true));
    assert(!doubleSubmit.submitted(true) && doubleSubmit.state() == State::Uncertain);
    assert(!doubleSubmit.retire(ok) && calls == 2);
    std::cout << "submission fence state tests passed\n";
}
