/*
 * Stand-in for libinput with only the functions the preload wraps or
 * calls, so the reload test runs without a compositor or input devices.
 * The scroll getter returns 10, so a factor f reads back as 10 * f.
 */

struct libinput_event {
	int type;
};

struct libinput_event_pointer {
	struct libinput_event base;
};

struct libinput_event_gesture {
	int unused;
};

struct libinput_event *libinput_event_pointer_get_base_event(struct libinput_event_pointer *event) {
	return &event->base;
}

int libinput_event_get_type(struct libinput_event *event) {
	return event->type;
}

double libinput_event_pointer_get_scroll_value(struct libinput_event_pointer *event, int axis) {
	(void) event;
	(void) axis;
	return 10.0;
}

double libinput_event_pointer_get_axis_value(struct libinput_event_pointer *event, int axis) {
	(void) event;
	(void) axis;
	return 10.0;
}

double libinput_event_pointer_get_scroll_value_v120(struct libinput_event_pointer *event, int axis) {
	(void) event;
	(void) axis;
	return 120.0;
}

double libinput_event_pointer_get_axis_value_discrete(struct libinput_event_pointer *event, int axis) {
	(void) event;
	(void) axis;
	return 1.0;
}

int libinput_event_pointer_get_axis_source(struct libinput_event_pointer *event) {
	(void) event;
	return 2; /* finger */
}

double libinput_event_gesture_get_scale(struct libinput_event_gesture *event) {
	(void) event;
	return 1.0;
}

double libinput_event_gesture_get_angle_delta(struct libinput_event_gesture *event) {
	(void) event;
	return 0.0;
}
