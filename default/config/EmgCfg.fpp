# ======================================================================
# FPP file for Emg configuration
# ======================================================================

module Svc {

  module EmgCfg {

    @ Maximum number of events kept in the event history
    constant MAX_EVENTS = 200;

    @ Maximum number of argument bytes kept per recorded event. Longer
    @ arguments are truncated and can only be verified up to this length
    constant MAX_EVENT_ARG_BYTES = 128;

    @ Number of telemetry samples kept from the telemetry tap. When full, the
    @ oldest sample is overwritten
    constant MAX_TLM_SAMPLES = 200;

    @ Maximum serialized bytes kept per telemetry sample. Covers every
    @ primitive type; longer values are truncated and cannot be verified
    constant MAX_TLM_SAMPLE_BYTES = 16;

    @ Default tolerance for comparing a floating-point telemetry value, used
    @ when a test does not give one
    constant DEFAULT_FLOAT_TOLERANCE = 0.001;

    @ Milliseconds between polls while a test waits for an event, telemetry
    @ value or command response
    constant POLL_PERIOD_MS = 10;

    @ Maximum number of tests in one suite
    constant MAX_TESTS_PER_SUITE = 100;

    @ Number of FATAL event ids saved in recoverable memory
    constant MAX_FATALS_SAVED = 3;

    @ Maximum number of non-comment lines read from the test control file
    constant MAX_CONTROL_LINES = 1000;

    @ Seconds to wait between tests, counted in schedIn ticks of 1 Hz
    constant WAIT_BETWEEN_TESTS_SEC = 10;

    @ Maximum length of a file path, and of a suite name
    constant MAX_PATH_LEN = 256;

    @ Maximum length of a suite name
    constant MAX_SUITE_NAME_LEN = 64;

  }

}
