// Sun, 18 Jun 2000
// Y.Takagi

#include <Alert.h>
#include <DataIO.h>
#include <Directory.h>
#include <File.h>
#include <Message.h>
#include <Url.h>

#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "IppClient.h"
#include "IppSetupDlg.h"
#include "IppTransport.h"
#include "IppDefs.h"
#include "DbgMsg.h"

#if (!__MWERKS__)
using namespace std;
#else 
#define std
#endif

IppTransport::IppTransport(BMessage *msg)
	: BDataIO()
{
	__url[0]  = '\0';
	__user[0] = '\0';
	__file[0] = '\0';
	strcpy(__format, "application/octet-stream");
	__jobid   = 0;
	__error   = false;

	DUMP_BMESSAGE(msg);

	const char *spool_path = msg->FindString(SPOOL_PATH);
	if (spool_path && *spool_path) {
		BDirectory dir(spool_path);
		DUMP_BDIRECTORY(&dir);

		dir.ReadAttr(IPP_URL, B_STRING_TYPE, 0, __url, sizeof(__url));
		if (__url[0] == '\0') {
			IppSetupDlg *dlg = new IppSetupDlg(&dir);
			if (dlg->Go() == B_ERROR) {
				__error = true;
				return;
			}
		}

		dir.ReadAttr(IPP_URL,    B_STRING_TYPE, 0, __url,    sizeof(__url));

		// Tell the printer what the driver produces, so that printers
		// without format detection accept the job. An explicit
		// "ipp:document-format" attribute on the printer wins.
		char format[sizeof(__format)] = "";
		char driver[B_FILE_NAME_LENGTH] = "";
		if (dir.ReadAttr(IPP_DOCUMENT_FORMAT, B_STRING_TYPE, 0, format,
				sizeof(format) - 1) > 0) {
			strlcpy(__format, format, sizeof(__format));
		} else if (dir.ReadAttr("Driver Name", B_STRING_TYPE, 0, driver,
				sizeof(driver) - 1) > 0) {
			if (strcmp(driver, "IPP Everywhere") == 0)
				strcpy(__format, "image/pwg-raster");
			else if (strcmp(driver, "PS Compatible") == 0)
				strcpy(__format, "application/postscript");
		}
		dir.ReadAttr(IPP_JOB_ID, B_INT32_TYPE,  0, &__jobid, sizeof(__jobid));
		__jobid++;
		if (__jobid > 255) {
			__jobid = 1;
		}
		dir.WriteAttr(IPP_JOB_ID, B_INT32_TYPE, 0, &__jobid, sizeof(__jobid));

		struct passwd *pwd = getpwuid(geteuid());
		if (pwd != NULL && pwd->pw_name != NULL && pwd->pw_name[0])
			strcpy(__user, pwd->pw_name);
		else
			strcpy(__user, "baron");

		sprintf(__file, "%s/%s@ipp.%" B_PRId32, spool_path, __user, __jobid);

		__fs.open(__file, ios::in | ios::out | ios::binary | ios::trunc);
		if (__fs.good()) {
			DBGMSG(("spool_file: %s\n", __file));
			return;
		}
	}
	__error = true;
}

IppTransport::~IppTransport()
{
	string error_msg;

	if (!__error && __fs.good()) {
		__fs.close();

		IppClient::Request request(IppClient::kPrintJob, __url);
		request.AddString(IppClient::kName, "requesting-user-name", __user);
		request.AddString(IppClient::kName, "job-name", "Haiku");
		request.AddString(IppClient::kMimeMediaType, "document-format",
			__format);

		BFile document(__file, B_READ_ONLY);
		IppClient::Response response;
		BString error;
		if (document.InitCheck() != B_OK) {
			__error = true;
			error_msg = "cannot read the spool file.";
		} else if (IppClient::Send(__url, request, &document, response,
				error) != B_OK) {
			__error = true;
			error_msg = error.String();
		} else if (!response.Succeeded()) {
			__error = true;
			error_msg = response.StatusText().String();
		}
	}

	unlink(__file);

	if (__error) {
		BAlert *alert = new BAlert("", error_msg.c_str(), "OK");
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
	}
}

ssize_t IppTransport::Read(void *, size_t)
{
	return 0;
}

ssize_t IppTransport::Write(const void *buffer, size_t size)
{
//	DBGMSG(("write: %d\n", size));

	if (!__fs.write((const char *)buffer, size)) {
		__error = true;
		return 0;
	}
//	return __fs.pcount();
	return size;
}
