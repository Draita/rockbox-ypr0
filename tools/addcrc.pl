#!/usr/bin/perl
# addcrc.pl <file>...: append the CRC32 that firmware/lc-rock.c checks before it
# runs a plugin or codec: that of crc_32(), little endian.
# addcrc.pl -c <file>...: check it instead.
use strict;
use warnings;

my @table = map { my $c = $_ << 24;
                  $c = $c & 0x80000000 ? ($c << 1 ^ 0x04c11db7) & 0xffffffff
                                       : $c << 1 for 1 .. 8;
                  $c } 0 .. 255;

my $check = @ARGV && $ARGV[0] eq '-c' && shift;
my $bad = 0;

foreach my $name (@ARGV)
{
    open(my $f, '+<:raw', $name) or die "$name: $!\n";
    my $data = do { local $/; <$f> };
    my $old = $check ? unpack('V', substr($data, -4, 4, '')) : 0;
    my $crc = 0xffffffff;
    $crc = ($crc << 8 & 0xffffffff) ^ $table[$crc >> 24 ^ $_]
        foreach unpack('C*', $data);
    if (!$check)
    {
        print $f pack('V', $crc) or die "$name: $!\n";
        close($f) or die "$name: $!\n";
    }
    elsif ($crc != $old)
    {
        print "$name: wrong CRC\n";
        $bad = 1;
    }
}
exit $bad;
