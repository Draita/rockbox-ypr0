#pragma once
struct storage_info
{
    unsigned int sector_size;
    unsigned int num_sectors;
    char *vendor, *product, *revision;
};
