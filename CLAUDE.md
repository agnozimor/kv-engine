# kv-engine — rules for Claude Code
- C++20 key-value storage engine. Follow docs/PLAN.md exactly; nothing is skipped. Deadline: v1.0.0 tagged Sat Dec 19, 2026.
- Build: cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build && ctest --test-dir build --output-on-failure
- Sanitizers: -DENABLE_ASAN=ON -DENABLE_UBSAN=ON (separate build dir), -DENABLE_TSAN=ON (separate build dir). Keep -Werror passing.
- Work one checklist item at a time: implement, test, make ctest pass, then commit with a clear message and tick the box in docs/PLAN.md.
- Never start a new item while any test, sanitizer, or crash test is failing.
- Loop new concurrency tests 20–50 times and crash tests as the plan says before calling them done.
- Push to origin main after each finished day section so CI runs; fix CI failures first.
- Keep docs/DESIGN.md current. Explain non-obvious code with short comments. Update NOTES.md at the end of each day: done, blocked, next.
- The owner is learning: in summaries, explain new concepts briefly.