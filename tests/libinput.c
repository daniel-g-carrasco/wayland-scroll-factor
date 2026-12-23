#include "libinput.h"

struct libinput_event *libinput_event_pointer_get_base_event(struct libinput_event_pointer *e) {
	return &e->base;
}

int libinput_event_get_type(struct libinput_event *e) {
	return e->type;
}

int libinput_event_pointer_get_axis_source(struct libinput_event_pointer *e) {
	return e->source;
}

double libinput_event_pointer_get_scroll_value(struct libinput_event_pointer *e, int axis) {
	(void) axis;
	return e->value;
}

double libinput_event_pointer_get_scroll_value_v120(struct libinput_event_pointer *e, int axis) {
	(void) axis;
	return e->value;
}

double libinput_event_pointer_get_axis_value(struct libinput_event_pointer *e, int axis) {
	(void) axis;
	return e->value;
}

double libinput_event_pointer_get_axis_value_discrete(struct libinput_event_pointer *e, int axis) {
	(void) axis;
	return e->value;
}

double libinput_event_gesture_get_scale(struct libinput_event_gesture *e) {
	return e->scale;
}

double libinput_event_gesture_get_angle_delta(struct libinput_event_gesture *e) {
	return e->angle;
}
