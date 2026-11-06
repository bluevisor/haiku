/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "PWG.h"
#include "PWGCap.h"
#include "PrinterDriver.h"


class PWGPrinterDriver : public PrinterDriver {
public:
	PWGPrinterDriver(BNode* printerFolder)
		:
		PrinterDriver(printerFolder)
	{
	}

	const char* GetSignature() const
	{
		return "application/x-vnd.ipp-everywhere";
	}

	const char* GetDriverName() const
	{
		return "IPP Everywhere";
	}

	const char* GetVersion() const
	{
		return "1.0";
	}

	const char* GetCopyright() const
	{
		return "IPP Everywhere (PWG Raster) driver Copyright © 2026 "
			"Haiku, Inc.\n";
	}

	PrinterCap* InstantiatePrinterCap(PrinterData* printerData)
	{
		return new PWGCap(printerData);
	}

	GraphicsDriver* InstantiateGraphicsDriver(BMessage* settings,
		PrinterData* printerData, PrinterCap* printerCap)
	{
		return new PWGDriver(settings, printerData, printerCap);
	}
};


PrinterDriver*
instantiate_printer_driver(BNode* printerFolder)
{
	return new PWGPrinterDriver(printerFolder);
}
