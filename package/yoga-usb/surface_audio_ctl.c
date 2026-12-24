/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The sound device's values that can be changed while the system runs (SurfaceAudio.cpp does the work). Reading is open to all,
 * changing needs root:
 *     sysctl kern.surface_sound_max            the loudest macOS may play, percent of full scale (20 unless the boot arguments say otherwise)
 *     sudo sysctl kern.surface_sound_max=40    5 to 100, from then on, until the next start
 *     sudo sysctl kern.surface_tone=10         the test tone once more, four seconds, at 1 to 30 percent of full scale (10 at the start)
 *     sysctl kern.surface_mic                  the microphones: 0 never, 1 while somebody records (the start), 2 whenever sound plays
 *     sudo sysctl kern.surface_mic_gain=30     their gain in dB, 0 to 40 (24 at the start), at once
 *     sudo sysctl kern.surface_sound_check=1   the start of sound step by step with the microphones listening; the result is in the log
 *     sudo sysctl kern.surface_sound_check=2   the microphones in every setting, how much they hiss (quiet room, 4 seconds); in the log
 *     sudo sysctl kern.surface_mic_setting=1   their pins and clock, 0 to 4 (SurfaceAudio.cpp lists them), from their next start
 *     sudo sysctl kern.surface_mic_quiet=0     the microphones' hiss between words left as it is; 1 lowered (the start), at once
 * All read -1, and a change is refused (ENXIO), in a boot without the sound device (surface-audio below 8, or its tone did not play).
 * Built with the BSD side's flags, as surface_cell_ctl.c is. */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern int surface_sound_ceiling(int percent);
extern int surface_tone_ask(int percent);
extern int surface_mic_mode(int mode);
extern int surface_sound_check(int which);
extern int surface_mic_setting(int setting);
extern int surface_mic_quiet(int on);
extern int surface_mic_gain(int gain);

static int
surface_sound_max SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_sound_ceiling(-1);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 5 || value > 100) {
		return EINVAL;
	}
	return surface_sound_ceiling(value) < 0 ? ENXIO : 0;
}

static int
surface_tone SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_sound_ceiling(-1) < 0 ? -1 : 0;
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 1 || value > 30) {
		return EINVAL;
	}
	return surface_tone_ask(value) ? ENXIO : 0;
}

static int
surface_check SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_sound_ceiling(-1) < 0 ? -1 : 0;
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 1 || value > 2) {
		return EINVAL;
	}
	return surface_sound_check(value) ? ENXIO : 0;
}

static int
surface_mic SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_mic_mode(-1);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 0 || value > 2) {
		return EINVAL;
	}
	return surface_mic_mode(value) < 0 ? ENXIO : 0;
}

static int
surface_mic_level SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_mic_gain(-1);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 0 || value > 40) {
		return EINVAL;
	}
	return surface_mic_gain(value) < 0 ? ENXIO : 0;
}

static int
surface_mic_choice SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_mic_setting(-1);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 0 || value > 4) {
		return EINVAL;
	}
	return surface_mic_setting(value) < 0 ? ENXIO : 0;
}

static int
surface_mic_hiss SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_mic_quiet(-1);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value != 0 && value != 1) {
		return EINVAL;
	}
	return surface_mic_quiet(value) < 0 ? ENXIO : 0;
}

SYSCTL_PROC(_kern, OID_AUTO, surface_mic_quiet, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_mic_hiss, "I", "Lower the microphones' hiss between words: 0 or 1");
SYSCTL_PROC(_kern, OID_AUTO, surface_mic_setting, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_mic_choice, "I", "Microphone pins and clock, 0 to 4");
SYSCTL_PROC(_kern, OID_AUTO, surface_sound_max, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_sound_max, "I", "Loudest sound, percent of full scale, 5 to 100");
SYSCTL_PROC(_kern, OID_AUTO, surface_tone, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_tone, "I", "Play the test tone, 1 to 30 percent of full scale");
SYSCTL_PROC(_kern, OID_AUTO, surface_mic, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_mic, "I", "Microphones: 0 never, 1 while somebody records, 2 whenever sound plays");
SYSCTL_PROC(_kern, OID_AUTO, surface_mic_gain, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_mic_level, "I", "Microphone gain, dB, 0 to 40");
SYSCTL_PROC(_kern, OID_AUTO, surface_sound_check, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_check, "I", "Run the start of sound with the microphones listening (write 1), or compare the microphones' settings (write 2)");
