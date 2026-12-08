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

    @ Bytes read from a data product file at a time. This is the only buffer
    @ EMG owns that is sized by a product; a product itself is never held in
    @ memory, so its size is limited by the file system and by MAX_DP_BYTES
    constant DP_CHUNK_BYTES = 512;

    @ Largest data product EMG will read, in bytes of the file. A larger one is
    @ refused when it is opened. This bounds how long a test can spend reading
    @ a product; it is not a memory bound
    constant MAX_DP_BYTES = 64 * 1024 * 1024;

    @ Most files EMG will examine when it looks for a data product in a
    @ directory. A directory with more is reported, and no product is chosen
    constant MAX_DP_FILES_SCANNED = 200;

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

    @ Maximum number of lines read from the test control file, counting blank and comment lines
    constant MAX_CONTROL_LINES = 1000;

    @ Seconds to wait between tests, counted in schedIn ticks of 1 Hz
    constant WAIT_BETWEEN_TESTS_SEC = 10;

    @ Longest line written to the run log, counting the timestamp and the newline.
    @ A longer line is cut and ends in "..."
    constant MAX_LOG_LINE = 256;

    @ Largest a run's log file may grow, in bytes. At the limit one "log full"
    @ line is written and later lines are dropped. Protects a small file system
    @ from a suite that logs without end
    constant MAX_LOG_BYTES = 1024 * 1024;

    @ Maximum length of a file path, and of a suite name
    constant MAX_PATH_LEN = 256;

    @ Maximum length of a suite name
    constant MAX_SUITE_NAME_LEN = 64;

  }

}
