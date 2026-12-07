# writes ntfy_topic.h from ntfy_topic.txt (topic is not secret, but is kept out of logs)
import os
d = os.path.dirname(os.path.abspath(__file__))
t = open(os.path.join(d, "ntfy_topic.txt")).read().strip()
assert t and all(c.isalnum() or c in "-_" for c in t)
open(os.path.join(d, "ntfy_topic.h"), "w").write('#pragma once\n#define NTFY_TOPIC "%s"\n' % t)
print("ntfy_topic.h written")
