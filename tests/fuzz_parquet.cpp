// SPDX-License-Identifier: MIT
// libFuzzer target for the Parquet footer reader; the input is the footer's Thrift FileMetaData.
#include "preview/Inspector.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    Inspector::parquetFooter(QByteArray::fromRawData(reinterpret_cast<const char *>(data), qsizetype(size)), {});
    return 0;
}
