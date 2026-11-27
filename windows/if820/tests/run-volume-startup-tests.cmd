@echo off
rem Legacy entrypoint: startup normalization is covered by the production
rem volume_sync lifecycle tests, including busy retries and gesture override.
call "%~dp0run-volume-sync-tests.cmd"
exit /b %errorlevel%
