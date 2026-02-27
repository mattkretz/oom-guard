oom-guard: main.cpp
	$(CXX) -O2 -std=gnu++20 -g0 -static-libstdc++ -static-libgcc -march=x86-64-v3 $< -o $@

exec: oom-guard
	./oom-guard
