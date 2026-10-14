# Audit the native harness's explicit TEST declarations and run_all_tests calls.
# Include every test-bearing header when invoking this script. POSIX awk only;
# native builds do not need Node or Python for this check.
/^[ \t]*TEST\([A-Za-z_][A-Za-z_0-9]*\)/ {
    name = $0
    sub(/^[ \t]*TEST\(/, "", name)
    sub(/\).*/, "", name)
    declared[name]++
    declaration_count++
    location[name] = FILENAME ":" FNR
}
# The syntax fixture has one hand-written function rather than a TEST macro.
/^[ \t]*(static[ \t]+)?int[ \t]+test_[A-Za-z_][A-Za-z_0-9]*\(void\)[ \t]*\{/ {
    name = $0
    sub(/^[ \t]*(static[ \t]+)?int[ \t]+test_/, "", name)
    sub(/\(.*/, "", name)
    declared[name]++
    declaration_count++
    location[name] = FILENAME ":" FNR
}
/^[ \t]*failed[ \t]*\+=[ \t]*test_[A-Za-z_][A-Za-z_0-9]*\(\);/ {
    name = $0
    sub(/^[ \t]*failed[ \t]*\+=[ \t]*test_/, "", name)
    sub(/\(.*/, "", name)
    registered[name]++
    registration_count++
}
END {
    for (name in declared) {
        if (declared[name] != 1) {
            print "test registration: duplicate declaration: " name
            bad = 1
        }
        if (!(name in registered)) {
            print "test registration: missing: " name " (" location[name] ")"
            bad = 1
        }
    }
    for (name in registered) {
        if (!(name in declared)) {
            print "test registration: unknown: " name
            bad = 1
        }
        if (registered[name] != 1) {
            print "test registration: duplicate call: " name
            bad = 1
        }
    }
    if (!declaration_count || !registration_count) {
        print "test registration: empty declarations or registrations"
        bad = 1
    }
    exit bad
}
