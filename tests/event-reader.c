#include "libinput.h"
#include <stdio.h>
#include <stdlib.h>

int main(void) {
	struct libinput_event_pointer finger = {{EVENT_FINGER}, SOURCE_FINGER, 10};
	struct libinput_event_pointer wheel = {{EVENT_WHEEL}, SOURCE_WHEEL, 120};
	struct libinput_event_pointer legacy = {{EVENT_AXIS}, SOURCE_WHEEL, 1};
	struct libinput_event_pointer legacy_finger = {{EVENT_AXIS}, SOURCE_FINGER, 10};
	struct libinput_event_pointer continuous = {{EVENT_CONTINUOUS}, SOURCE_CONTINUOUS, 10};
	struct libinput_event_gesture gesture = {1, 12};
	const char *preload = getenv("LD_PRELOAD");
	puts(preload == NULL ? "(none)" : preload);
	fflush(stdout);

	while (scanf("%lf", &gesture.scale) == 1) {
		printf("%.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g\n",
			libinput_event_pointer_get_scroll_value(&finger, VERTICAL),
			libinput_event_pointer_get_scroll_value(&finger, HORIZONTAL),
			libinput_event_pointer_get_scroll_value_v120(&wheel, VERTICAL),
			libinput_event_pointer_get_axis_value_discrete(&legacy, VERTICAL),
			libinput_event_pointer_get_scroll_value(&continuous, VERTICAL),
			libinput_event_gesture_get_scale(&gesture),
			libinput_event_gesture_get_angle_delta(&gesture),
			libinput_event_pointer_get_axis_value(&legacy_finger, VERTICAL));
		fflush(stdout);
	}
	return 0;
}
