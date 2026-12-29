#include "sus/diag/logging.hpp"
#include <vector>

std::string sus_test_format_from_log_tu(const std::vector<int>& v) {
	return SHOW(v);
}
