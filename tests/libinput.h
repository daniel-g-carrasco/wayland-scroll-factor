#ifndef WSF_TEST_LIBINPUT_H
#define WSF_TEST_LIBINPUT_H

enum {
	VERTICAL = 0,
	HORIZONTAL = 1,
	SOURCE_WHEEL = 1,
	SOURCE_FINGER = 2,
	SOURCE_CONTINUOUS = 3,
	EVENT_AXIS = 403,
	EVENT_WHEEL = 404,
	EVENT_FINGER = 405,
	EVENT_CONTINUOUS = 406,
};

struct libinput_event { int type; };
struct libinput_event_pointer {
	struct libinput_event base;
	int source;
	double value;
};
struct libinput_event_gesture { double scale, angle; };

struct libinput_event *libinput_event_pointer_get_base_event(struct libinput_event_pointer *e);
int libinput_event_get_type(struct libinput_event *e);
int libinput_event_pointer_get_axis_source(struct libinput_event_pointer *e);
double libinput_event_pointer_get_scroll_value(struct libinput_event_pointer *e, int axis);
double libinput_event_pointer_get_scroll_value_v120(struct libinput_event_pointer *e, int axis);
double libinput_event_pointer_get_axis_value(struct libinput_event_pointer *e, int axis);
double libinput_event_pointer_get_axis_value_discrete(struct libinput_event_pointer *e, int axis);
double libinput_event_gesture_get_scale(struct libinput_event_gesture *e);
double libinput_event_gesture_get_angle_delta(struct libinput_event_gesture *e);

#endif
