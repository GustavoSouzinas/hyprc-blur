# Cursor replacement checks

Run these checks in a disposable Hyprland 0.57.2 session with matching headers.
The standalone tests do not exercise compositor callbacks or OpenGL.

1. Enable `plugin.cursor_blur.hide_cursor_on_motion` and set a low
   `hide_speed`. Move quickly, then stop. The cursor should remain visible at
   its hotspot while the trail fades.
2. Use an application with an animated Wayland cursor. Confirm the animation
   continues during fast motion and after stopping.
3. Disable the effect and verify the native cursor still appears. Test a
   cursor-inclusive and a cursor-excluding screen capture, and confirm the
   capture contains the cursor only when requested.
4. Repeat with two outputs and a cursor crossing their boundary.
5. With a pointer transformer installed, compare the trail and visible cursor.
   The trail should follow the native cursor's untransformed position.
