#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check boot diagnostics and the optional LTE form with mocked HII and UEFI variable services."""
from pathlib import Path
import subprocess, tempfile
here=Path(__file__).resolve().parent
with tempfile.TemporaryDirectory(prefix='t70-hii-diagnostic-') as d:
    for name,flags in [('modem',[]),('no-modem',['-DT70_DISABLE_MODEM=1'])]:
        exe=Path(d)/name
        subprocess.run(['clang','-std=c11','-fshort-wchar','-Wall','-Wextra','-Werror',
            '-fsanitize=address,undefined','-fno-sanitize-recover=all',*flags,
            str(here/'T70HiiDiagnosticTest.c'),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
# Confirm integration in the actual form update, before existing menu entries,
# and lifetime reset before package removal. Do not compile or run the UI.
source=(here.parents[3]/'Mu_Basecore/MdeModulePkg/Application/UiApp/FrontPage.c').read_text()
update=source[source.index('\nUpdateFrontPageForm ('):source.index('\nInitializeFrontPage (')]
assert update.index('AppendT70BootDiagnostic') < update.index('UiCustomizeFrontPage') < update.index('HiiUpdateForm')
assert source.index('ResetT70DiagnosticStrings ();') < source.index('HiiRemovePackages (gFrontPagePrivate.HiiHandle);')
callback=source[source.index('FrontPageCallback ('):source.index('UpdateFrontPageForm (')]
assert '#ifndef T70_DISABLE_MODEM' in callback and 'QuestionId == T70_MODEM_RADIO_QUESTION_ID' in callback
assert 'ReadT70ModemRadio ()' in callback and 'SetT70ModemRadio (' in callback
assert 'EFI_BROWSER_ACTION_REQUEST_FORM_APPLY' in callback
assert '#ifndef T70_DISABLE_MODEM' in update and 'AppendT70ModemRadioSetting' in update
print('FrontPage wiring: diagnostics order and guarded modem callback/form insertion confirmed')
