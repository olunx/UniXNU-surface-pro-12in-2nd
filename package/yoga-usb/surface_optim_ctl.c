/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Switches of branch optim that can be thrown while the system runs, each the way back from something new:
 *     sudo sysctl kern.surface_touch_fingers=0   the touchscreen makes the one pointer again (1: fingers to macOS as a touch screen;
 *                                                SurfaceInput.cpp, surface_screen.h)
 *     sudo sysctl kern.surface_cpu_governor=0    the processor at its ceiling again (1: its speed follows the load; SurfacePerf.cpp,
 *                                                SurfaceGovernor.h)
 *     sudo sysctl kern.surface_volume_swap=1     the two volume buttons turned round (0: the one next to the power key is up; SurfaceSleep.cpp)
 *     sudo sysctl kern.surface_dp=N              how far the external display goes (SurfaceDp.cpp): below 2 the ports' reports are
 *                                                logged and acknowledged, 2 a display that is plugged in is asked what it is, 3 a
 *                                                display on all four lanes gets the controller's test picture, 4 a picture from
 *                                                memory through the display processor, 5 the display is a second screen of
 *                                                macOS (only in a start with dp:5: its service is made at the start). The start's value
 *                                                is the boot switch's (surface-dp, or dp:N in surface-on); with that at 0 nothing
 *                                                runs and this does nothing.
 *     sudo sysctl kern.surface_dp_try=N          which way the test picture is sent: 0 the one known to work, at once; 1 to 5 one of
 *                                                the five ways alone; 8 as 0 without the picture from memory; 9 the five in turn
 *                                                with the measuring (SurfaceDp.cpp)
 *     sudo sysctl kern.surface_screen_tone=N     how the external screen's frames are taken (SurfaceExternalDisplay.cpp): 1, the start's
 *                                                value, half-float frames are taken as already encoded for the screen (the owner,
 *                                                2027-01-01: with 0 the Studio Display is too pale, with 1 right, with 2 wrong); 0 they
 *                                                are taken as linear light, as the built-in screen's are; 2 as 1 and shown as the linear
 *                                                light the codes stand for. It shows with the screen's next frame.
 *     sudo sysctl kern.surface_screen_crew=N     how many helper threads put the external screen's frame into its buffer beside the thread
 *                                                that has it (surface_screen_copy.h): 3 at the start, 0 to 3; 0 is one thread, as before.
 *     sudo sysctl kern.surface_screen_sizes=1    the external screen with larger sizes on offer than the display's picture, from the next
 *                                                time a display is plugged in: for 3840 x 2160, macOS starts at 5120 x 2880 (2560 x 1440
 *                                                points) and can choose 4608 x 2592 or the picture's own in its settings; it draws at that
 *                                                size and the copy fits each frame onto the picture, which takes longer. 0: the picture's
 *                                                own size alone. -1, the start's value: 1 in the start without a key, 0 in an entry of
 *                                                the menu. 4608 x 2592 ran on build 41acc4f; 5120 x 2880 stayed black there.
 *     sudo sysctl kern.surface_inner=1           look at the internal disk's partition table once and log where this port may write
 *                                                (SurfaceUfs.cpp, surface_inner.c). It reads only.
 *     sudo sysctl kern.surface_inner=2           plan putting this system onto the internal disk: what goes where, does it fit. Reads only.
 *                                                3 installs, 4 updates the system there and keeps its Data, 9 installs over it and drops its Data:
 *                                                all three refused (EPERM) while the gate is shut (SurfaceInstall.cpp). It reads 1 in a
 *                                                start from the internal disk, 0 in any other
 *     sysctl kern.surface_logs_copy=1            the internal disk's logs onto the USB system disk, for the Mac's --dump-log. Without a password:
 *                                                it writes nothing but that place on this port's own disk. Reads 1 on its way, 2 done,
 *                                                -1 no such disk plugged in, -2 failed (the log says why)
 *     sysctl kern.surface_inner_percent          how far the copy is; 100 done, -1 not asked for, -2 ended with an error
 *     sysctl kern.surface_windows=1              the next start goes to Windows, once; 0 takes it back. Without a password: it is a note on
 *                                                this port's own disk, and the menu bar tool sets it before it restarts the machine
 *     sysctl kern.surface_temp_chip kern.surface_temp_gpu   the chip's hottest sensor and the GPU's own, tenths of a degree
 *     sudo sysctl kern.surface_camera=N          the cameras, by hand, each once (SurfaceCamera.cpp): 1 power and clocks, 2 the chip's own test
 *                                                picture to memory, 3 the front sensor, 4 the rear one (each about five seconds, with the
 *                                                indicator light's pin), 5 that pin alone for five seconds.
 *     sudo sysctl kern.surface_camera_way=N      how the cameras are described to macOS (package/camera reads it as it starts): 0 as
 *                                                cameras of another kind, 1 as added ones, 2 not at all (macOS has no camera then), 3 the
 *                                                front one as built into the machine (0 until 2026-12-29). By hand only: build aa133c7 ran with 1 and Photo Booth ended by itself all the
 *                                                same; 2 answers whether it does so without a camera. Read as the cameras' program
 *                                                starts: sudo killall SurfaceCamera after a change.
 *     sudo sysctl kern.surface_camera_pattern=N  which colour the sensor's first pixel sees, for the pictures macOS gets (package/camera
 *                                                reads it as a stream starts): 0 as the port has it (green red / blue green), 1 that
 *                                                same pattern by name, 2 red green / green blue, 3 blue green / green red, 4 green
 *                                                blue / red green. For finding out by eye; close the program showing the camera and
 *                                                open it again.
 *     sudo sysctl kern.surface_camera_mirror=1   the front camera's picture turned round left to right, for everything macOS does with it
 *                                                (what is recorded and what others see too: writing reads backwards); 0 as the sensor
 *                                                sees. Read with every picture.
 *     sudo sysctl kern.surface_camera_rear=N     the rear camera's picture: 3 turned by half a turn (the start's own: the owner saw it upside down,
 *                                                build 8d4626a), 2 top and bottom changed alone, 1 left and right alone, 0 as the sensor sees.
 *     sudo sysctl kern.surface_airdrop_near=N    AirDrop while the network is on a channel it does not use (scripts/build-surface-wifi.py):
 *                                                1 its channel beside the network's while a device is near, a minute at the most; 0 short
 *                                                visits alone, as before; 2 beside the network's all the time AirDrop is on (slower network).
 *     sudo sysctl kern.surface_hz=90             the built-in screen at 90 Hz for 20 seconds, then back (SurfaceHz.cpp); 91 and 92 stay there, 60 goes
 *                                                back; 93 a try with the panel put to sleep first; 94 eleven timings of three seconds each, to tell apart what the panel does not take. macOS still draws 60 pictures a second: this is about the panel. Reads the rate now.
 *     sudo sysctl kern.surface_wifi6=1           Wi-Fi's 6 GHz band (SurfaceWifi6.h): its channels are in the list the card is said to support and a
 *                                                scan's 6 GHz channels go to the radio; 0 leaves the band out, as before. -1 until set: then it
 *                                                goes by the start (on, since 2026-12-31; surface-wifi6=0 is off). Turn Wi-Fi off and on after changing it.
 *     sudo sysctl kern.surface_usb_apple=1       the USB-C port without the system disk under macOS's own USB driver (SurfaceUsbApple.cpp): what is
 *                                                plugged in there is given up and found again by macOS, and every kind of USB device macOS knows
 *                                                works there. 0 gives the port back to this port's small driver. Until the next start. Reads 1 or
 *                                                0, or minus the step at which macOS's driver did not start.
 *     sudo sysctl kern.surface_video=N           the video unit by hand, once (SurfaceVideo.cpp): 1 power, 2 its view of the memory, 3 its firmware,
 *                                                4 one small picture decoded, 5 and six short streams of real sizes (H.264, H.265, VP9, AV1 at
 *                                                1920x1080, H.264 and ten-bit H.265 at 3840x2160); all of it taken back at the end. Reads how far the last run came,
 *                                                or minus the reason it did not. macOS's playback does not use the unit yet.
 *     sudo sysctl kern.surface_sleep_save=N      what is switched off for the length of a sleep, 0 to 4 (SurfaceSave.cpp): 1 the picture, 2 and the GPU and
 *                                                the empty USB port, 3 and the system disk's link, 4 and the cores' cluster. Until the next start.
 * Built with the BSD side's flags, as surface_cell_ctl.c is. */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

int surface_touch_fingers = 1;
int surface_cpu_governor = 1;
int surface_volume_swap = 0;
int surface_dp_stage = 0;
int surface_dp_try = 0;
int surface_screen_tone = 1;
int surface_screen_crew = 3;
int surface_screen_sizes = -1;
int surface_camera_way = 0;
int surface_camera_pattern = 0;
int surface_camera_mirror = 0;
int surface_camera_rear = 3;
int surface_wifi6 = -1;
int surface_wifi_up;              /* SurfaceWifiStack.cpp: 1 once the card has answered and AirDrop's interface is started */
int surface_wifi_p2p;             /* SurfaceWifiStack.cpp: the peer-to-peer service asked before the card had answered: 1 kept waiting and served, -1 refused */
extern unsigned int surface_awdl_near_way;                     /* the Wi-Fi component's, 1 */
extern int surface_inner_do(int);
extern int surface_inner_percent(void);
extern int surface_inner_running(void);
extern int surface_logs_copy(int);
extern int surface_windows_next(int);
extern int surface_camera_try(int);
extern int surface_temperature(int gpu);
extern int surface_hz_set(int);
extern int surface_usb_apple_set(int);
extern int surface_usb_apple_now(void);
extern int surface_hz_now(void);
extern int surface_video_set(int);
extern int surface_save_set(int);
extern int surface_save_level(void);
extern int surface_video_now(void);

static int
surface_inner SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_inner_running();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	switch (surface_inner_do(value)) {
	case 0:
		return 0;
	case 2:
		return EPERM;
	case 3:
		return EINVAL;
	default:
		return EBUSY;
	}
}

static int
surface_inner_far SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_inner_percent();
	return sysctl_handle_int(oidp, &value, 0, req);
}

static int
surface_logs SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_logs_copy(0);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value != 1) {
		return EINVAL;
	}
	return surface_logs_copy(1) ? EBUSY : 0;
}

static int
surface_windows SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	static int noted;
	int value = noted;
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value != 0 && value != 1) {
		return EINVAL;
	}
	if (surface_windows_next(value)) {
		return EIO;
	}
	noted = value;
	return 0;
}

/* The chip's hottest sensor and the GPU's own, in tenths of a degree, for the menu bar app; no value (ENXIO) while none is valid. */
static int
surface_temp SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
	int value = surface_temperature(arg2);
	if (value <= 0) {
		return ENXIO;
	}
	return sysctl_handle_int(oidp, &value, 0, req);
}

static int
surface_camera SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = 0;
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 1 || value > 5) {
		return EINVAL;
	}
	return surface_camera_try(value) ? EBUSY : 0;
}

static int
surface_hz SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_hz_now();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	switch (surface_hz_set(value)) {
	case 0:
		return 0;
	case 1:
		return EINVAL;
	default:
		return EBUSY;
	}
}

static int
surface_usb_apple SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_usb_apple_now();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	switch (surface_usb_apple_set(value)) {
	case 0:
		return 0;
	case 1:
		return EINVAL;
	default:
		return ENXIO;
	}
}

static int
surface_video SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_video_now();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	switch (surface_video_set(value)) {
	case 0:
		return 0;
	case 1:
		return EINVAL;
	default:
		return EBUSY;
	}
}

SYSCTL_INT(_kern, OID_AUTO, surface_touch_fingers, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_touch_fingers, 0, "Touchscreen fingers to macOS as a touch screen (1) or as one pointer (0)");
SYSCTL_INT(_kern, OID_AUTO, surface_dp, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_dp_stage, 0, "External display: 1 log the ports' reports, 2 ask the display, 3 the test picture, 4 a picture from memory through the display processor, 5 a second screen of macOS");
SYSCTL_INT(_kern, OID_AUTO, surface_dp_try, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_dp_try, 0, "External display, the test picture: 0 the known one, 1 to 5 that way alone, 8 no memory picture, 9 five in turn");
SYSCTL_INT(_kern, OID_AUTO, surface_screen_tone, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_screen_tone, 0, "External screen, how its frames are taken: 1 half-float as already encoded (default), 0 as linear light, 2 shown as linear light");
SYSCTL_INT(_kern, OID_AUTO, surface_screen_crew, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_screen_crew, 0, "External screen: helper threads for a frame's copy, 0 to 3");
SYSCTL_INT(_kern, OID_AUTO, surface_screen_sizes, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_screen_sizes, 0, "External screen: 1 offers macOS larger sizes than the display's picture at the next plugging in (the copy fits the frames), 0 the picture's own, -1 larger ones in the start without a key alone");
SYSCTL_PROC(_kern, OID_AUTO, surface_inner, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_inner, "I", "The internal disk: 1 look, 2 plan (both read only), 3 install, 4 update, 9 install anew (shut)");
SYSCTL_PROC(_kern, OID_AUTO, surface_logs_copy, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_logs, "I", "The internal disk's logs onto the USB system disk (1)");
SYSCTL_PROC(_kern, OID_AUTO, surface_inner_percent, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_inner_far, "I", "The copy onto the internal disk, percent");
SYSCTL_PROC(_kern, OID_AUTO, surface_windows, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_windows, "I", "The next start goes to Windows, once (1)");
SYSCTL_INT(_kern, OID_AUTO, surface_camera_way, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_camera_way, 0, "Cameras for macOS described as cameras of another kind (0), as added cameras (1), none (2), or the front one as built in (3)");
SYSCTL_INT(_kern, OID_AUTO, surface_camera_pattern, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_camera_pattern, 0, "The cameras' colour pattern for macOS: 0 the port's own, 1 to 4 by hand");
SYSCTL_INT(_kern, OID_AUTO, surface_camera_mirror, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_camera_mirror, 0, "The front camera's picture as the sensor sees it (0) or turned round left to right (1)");
SYSCTL_INT(_kern, OID_AUTO, surface_camera_rear, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_camera_rear, 0, "The rear camera's picture: 0 as the sensor sees it, 1 left and right changed, 2 top and bottom, 3 both");
SYSCTL_INT(_kern, OID_AUTO, surface_airdrop_near, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_awdl_near_way, 0, "AirDrop's channel beside the network's: 1 while a device is near, 0 never, 2 always");
SYSCTL_INT(_kern, OID_AUTO, surface_volume_swap, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_volume_swap, 0, "The two volume buttons turned round (1) or not (0)");
SYSCTL_INT(_kern, OID_AUTO, surface_cpu_governor, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_cpu_governor, 0, "Processor speed follows the load (1) or stays at its ceiling (0)");
SYSCTL_PROC(_kern, OID_AUTO, surface_temp_chip, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_temp, "I", "The chip's hottest temperature sensor, tenths of a degree C");
SYSCTL_PROC(_kern, OID_AUTO, surface_temp_gpu, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 1, surface_temp, "I", "The GPU's hottest temperature sensor, tenths of a degree C");
SYSCTL_PROC(_kern, OID_AUTO, surface_camera, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_camera, "I", "Cameras, once: 1 clocks, 2 the chip's test picture, 3 front sensor, 4 rear sensor; 5 the indicator light alone");
static int
surface_sleep_save SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_save_level();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	return surface_save_set(value) ? EINVAL : 0;
}

SYSCTL_PROC(_kern, OID_AUTO, surface_sleep_save, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_sleep_save, "I", "What is switched off while the system sleeps: 0 to 4");
SYSCTL_PROC(_kern, OID_AUTO, surface_hz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_hz, "I", "The built-in screen: 90 tries 90 Hz for 20 seconds, 91 and 92 stay, 93 tries with a sleep, 94 tries eleven timings, 60 goes back");
SYSCTL_INT(_kern, OID_AUTO, surface_wifi6, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_wifi6, 0, "Wi-Fi's 6 GHz band: 1 offered and scanned, 0 left out, -1 as the start says");
SYSCTL_INT(_kern, OID_AUTO, surface_wifi_up, CTLFLAG_RD | CTLFLAG_LOCKED, &surface_wifi_up, 0, "Wi-Fi: 1 once the card has answered and AirDrop's interface is started (read only)");
SYSCTL_INT(_kern, OID_AUTO, surface_wifi_p2p, CTLFLAG_RD | CTLFLAG_LOCKED, &surface_wifi_p2p, 0, "Wi-Fi: the peer-to-peer service asked before the card had answered: 1 kept waiting and served, -1 refused, 0 it did not (read only)");
SYSCTL_PROC(_kern, OID_AUTO, surface_usb_apple, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_usb_apple, "I", "The USB-C port without the system disk: 1 macOS's own USB driver runs it, 0 this port's small one");
SYSCTL_PROC(_kern, OID_AUTO, surface_video, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_video, "I", "The video unit, once: 1 power, 2 its memory, 3 its firmware, 4 one picture decoded, 5 and streams of real sizes");
