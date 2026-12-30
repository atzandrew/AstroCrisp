/* macOS's thread priorities do nothing here */
#pragma once
#define pthread_set_qos_class_self_np(class, priority) ((void)0)
#define pthread_attr_set_qos_class_np(attributes, class, priority) 0
