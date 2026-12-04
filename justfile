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
	status=0; build/test/tests/integration/ryx_invoice_request 2>&1 || status=$?; test "$status" -eq 1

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

bench_flags := "-std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti -Iinclude -Itests/harness -Ibenchmarks"
payment_sources := "benchmarks/payments/order.cpp benchmarks/payments/workflow.cpp"
trading_sources := "benchmarks/trading/market.cpp benchmarks/trading/workflow.cpp"

@bench iterations="500000": (bench-trading iterations) (bench-payments iterations)

@bench-info:
	mkdir -p build/bench
	awk -F ': ' '/^model name|^Hardware/ { print "CPU: " $2; exit }' /proc/cpuinfo
	"${CXX:-c++}" --version | sed -n '1p'
	printf '%s\n' 'C++23, -O3, -DNDEBUG, -fno-exceptions, -fno-rtti'

@bench-trading iterations="500000": bench-info
	"${CXX:-c++}" {{bench_flags}} benchmarks/trading/main.cpp {{trading_sources}} -o build/bench/trading
	"${CXX:-c++}" {{bench_flags}} -DRYX_BENCH_ALLOCATIONS benchmarks/trading/main.cpp {{trading_sources}} benchmarks/allocations.cpp -o build/bench/trading-allocations
	build/bench/trading {{iterations}}
	build/bench/trading-allocations {{iterations}}

@bench-payments iterations="500000": (bench-payments-fast iterations) bench-delays

@bench-payments-fast iterations="500000": bench-info
	"${CXX:-c++}" {{bench_flags}} benchmarks/payments/main.cpp {{payment_sources}} -o build/bench/payments
	"${CXX:-c++}" {{bench_flags}} -DRYX_BENCH_ALLOCATIONS benchmarks/payments/main.cpp {{payment_sources}} benchmarks/allocations.cpp -o build/bench/payments-allocations
	build/bench/payments {{iterations}}
	build/bench/payments-allocations

@bench-delays: bench-info
	"${CXX:-c++}" {{bench_flags}} benchmarks/payments/delayed.cpp {{payment_sources}} -o build/bench/delayed
	build/bench/delayed

@bench-audit iterations="200000":
	python3 benchmarks/audit.py --iterations {{iterations}}
