#pragma once

// EGL/GL handle comparison is a conservative deletion check, not proof of
// context lifetime, completion, share-group identity, or freedom from handle
// reuse. Never delete context-local names against another current context.
template<class Context, class Display>
constexpr bool ownsCurrentGlContext(Context ownerContext, Display ownerDisplay,
                                    Context currentContext, Display currentDisplay,
                                    Context noContext, Display noDisplay) {
    return ownerContext != noContext && ownerDisplay != noDisplay &&
           ownerContext == currentContext && ownerDisplay == currentDisplay;
}

template<class Display>
constexpr bool ownsCurrentEglDisplay(Display ownerDisplay, Display currentDisplay, Display noDisplay) {
    return ownerDisplay != noDisplay && ownerDisplay == currentDisplay;
}
