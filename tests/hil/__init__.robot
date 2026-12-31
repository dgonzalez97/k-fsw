*** Settings ***
# Robot marks valid dry-run tests PASS but skips the suite setup.
Metadata       KFSW execution    preview
Suite Setup    Set Suite Metadata    KFSW execution    executed
Test Setup    Run Keyword If    'physical' in $TEST_TAGS    Prepare Board Fixture
