set shell := ["bash", "-eu", "-o", "pipefail", "-c"]

alias f := format
alias fc := format-check
alias l := lint
alias b := build
alias t := test
alias s := sanitizers
alias nx := no-exceptions
alias c := clean

cpp_sources := "find include tests -type f \\( -name '*.cpp' -o -name '*.hpp' \\) -print0"

# symlink compile_commands.json to repo root for clangd lsp. Run this once upon setup.
@ln:
	cmake --preset test
	ln -sfn build/test/compile_commands.json compile_commands.json

@format:
	{{cpp_sources}} | xargs -0 -r clang-format -i

@format-check:
	{{cpp_sources}} | xargs -0 -r clang-format --dry-run --Werror

@build: ln
	cmake --build --preset test

@test: build
	ctest --preset test

@visual-error: ln
	cmake --build --preset test --target ryx_invoice_request
	status=0; build/test/tests/exceptions/ryx_invoice_request 2>&1 || status=$?; test "$status" -eq 1

# verify ryx compiles and passes all non-throwing tests with -fno-exceptions -fno-rtti.
@no-exceptions:
	cmake --preset no-exceptions
	cmake --build --preset no-exceptions
	ctest --preset no-exceptions

@lint: format-check
	python3 lint/check.py
	cmake --preset lint
	run-clang-tidy -p build/lint -j 2 -quiet
	mapfile -d '' -t headers < <(find include tests -type f -name '*.hpp' -print0); clang-tidy --checks='-*,misc-include-cleaner' "${headers[@]}" -- -x c++ -std=c++23 -Iinclude
	cppcheck --project=build/lint/compile_commands.json --enable=warning,performance,portability --error-exitcode=1 --inline-suppr --suppress=missingIncludeSystem --suppress=unmatchedSuppression --std=c++23

@sanitizers:
	for preset in asan ubsan; do cmake --preset "$preset" && cmake --build --preset "$preset" && ctest --preset "$preset" || exit; done

@clean:
	cmake -E rm -rf build compile_commands.json

@_bench-build mode:
	mkdir -p build/bench
	flags=(); sources=(benchmarks/bench.cpp); \
	case "{{mode}}" in \
		allocations) flags+=(-DRYX_COUNT_ALLOCATIONS); sources+=(benchmarks/support/allocations.cpp) ;; \
		sync-probe) sources=(benchmarks/diagnostics/sync_probe.cpp) ;; \
	esac; \
	"${CXX:-c++}" -std=c++23 -O3 -DNDEBUG "${flags[@]}" \
		-I"${RYX_BENCH_INCLUDE:-include}" -Ibenchmarks/support -Itests/harness \
		"${sources[@]}" benchmarks/support/operations.cpp -o "build/bench/{{mode}}"

@bench iterations="100000": (_bench-build "timing") (_bench-build "allocations")
	build/bench/timing {{iterations}}
	build/bench/allocations
	build/bench/timing --sizes

@bench-check: (_bench-build "allocations")
	build/bench/allocations --check >/dev/null

@bench-size *args:
	python3 benchmarks/size.py {{args}}

@bench-sync iterations="1000000": (_bench-build "sync-probe")
	build/bench/sync-probe {{iterations}}
