#pragma once

namespace northlight::hosting
{

// macOS: the plain NSView a CLAP plugin's GUI is put in (ClapEditor), made in
// Objective-C++ so the rest of the hosting code stays C++. The caller owns the view
// until it releases it. Message thread only.
void* createClapHostView(int width, int height);
void releaseClapHostView(void* view);

} // namespace northlight::hosting
