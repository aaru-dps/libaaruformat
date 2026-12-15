// /***************************************************************************
// Aaru Data Preservation Suite
// ----------------------------------------------------------------------------
//
// Filename       : aaruformat.hexpat
// Author(s)      : Natalia Portillo <claunia@claunia.com>
//
// Component      : ImHex pattern for parsing AaruFormat.
// Version        : 1.00
//
// --[ Description ] ----------------------------------------------------------
//
//     Parses AaruFormat files.
//
// --[ History ] --------------------------------------------------------------
//
//     1.00: Initial release.
//
// --[ License ] --------------------------------------------------------------
//
//     This program is free software: you can redistribute it and/or modify
//     it under the terms of the GNU General Public License as
//     published by the Free Software Foundation, either version 3 of the
//     License, or (at your option) any later version.
//
//     This program is distributed in the hope that it will be useful,
//     but WITHOUT ANY WARRANTY; without even the implied warranty of
//     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//     GNU General Public License for more details.
//
//     You should have received a copy of the GNU General Public License
//     along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// ----------------------------------------------------------------------------
// Copyright © 2011-2025 Natalia Portillo
// ****************************************************************************/

#pragma author Nat Portillo <claunia@claunia.com>
#pragma description AaruFormat parser
#pragma endian little
#pragma magic [ 44 49 43 4D 46 52 4D 54 ] @ 0x00 // DICMFRMT
#pragma magic [ 41 41 52 55 46 52 4D 54 ] @ 0x00 // AARUFRMT

#ifdef __IMHEX__
    import hex.core;
#endif

import type.base;
import type.guid;
import type.size;
import type.time;

#define DIC_MAGIC "DICMFRMT"
#define AARU_MAGIC "AARUFRMT"

enum MediaType : u32
{
    Unknown = 0,
    UnknownMO = 1,
    GENERIC_HDD = 2,
    Microdrive  = 3,
    Zone_HDD    = 4,
    FlashDrive = 5,
    UnknownTape = 6,

    CD = 10,
    CDDA = 11,
    CDG = 12,
    CDEG = 13,
    CDI = 14,
    CDROM = 15,
    CDROMXA = 16,
    CDPLUS = 17,
    CDMO = 18,
    CDR = 19,
    CDRW = 20,
    CDMRW = 21,
    VCD = 22,
    SVCD = 23,
    PCD = 24,
    SACD = 25,
    DDCD = 26,
    DDCDR = 27,
    DDCDRW = 28,
    DTSCD = 29,
    CDMIDI = 30,
    CDV = 31,
    PD650 = 32,
    PD650_WORM = 33,
    CDIREADY = 34,
    FMTOWNS = 35,

    DVDROM = 40,
    DVDR = 41,
    DVDRW = 42,
    DVDPR = 43,
    DVDPRW = 44,
    DVDPRWDL = 45,
    DVDRDL = 46,
    DVDPRDL = 47,
    DVDRAM = 48,
    DVDRWDL = 49,
    DVDDownload = 50,

    HDDVDROM = 51,
    HDDVDRAM = 52,
    HDDVDR = 53,
    HDDVDRW = 54,
    HDDVDRDL = 55,
    HDDVDRWDL = 56,

    BDROM = 60,
    BDR = 61,
    BDRE = 62,
    BDRXL = 63,
    BDREXL = 64,
    UHDBD  = 65,

    EVD = 70,
    FVD = 71,
    HVD = 72,
    CBHD = 73,
    HDVMD = 74,
    VCDHD = 75,
    SVOD = 76,
    FDDVD = 77,

    LD = 80,
    LDROM = 81,
    LDROM2 = 82,
    LVROM = 83,
    MegaLD = 84,

    HiMD = 90,
    MD = 91,
    MDData = 92,
    MDData2 = 93,
    MD60 = 94,
    MD74 = 95,
    MD80 = 96,

    UDO = 100,
    UDO2 = 101,
    UDO2_WORM = 102,

    PlayStationMemoryCard = 110,
    PlayStationMemoryCard2 = 111,
    PS1CD = 112,
    PS2CD = 113,
    PS2DVD = 114,
    PS3DVD = 115,
    PS3BD = 116,
    PS4BD = 117,
    UMD = 118,
    PlayStationVitaGameCard = 119,
    PS5BD = 120,

    XGD = 130,
    XGD2 = 131,
    XGD3 = 132,
    XGD4 = 133,

    MEGACD = 150,
    SATURNCD = 151,
    GDROM = 152,
    GDR = 153,
    SegaCard = 154,
    MilCD = 155,

    HuCard = 170,
    SuperCDROM2 = 171,
    JaguarCD = 172,
    ThreeDO = 173,
    PCFX = 174,
    NeoGeoCD = 175,
    CDTV = 176,
    CD32 = 177,
    Nuon = 178,
    Playdia = 179,

    Apple32SS = 180,
    Apple32DS = 181,
    Apple33SS = 182,
    Apple33DS = 183,
    AppleSonySS = 184,
    AppleSonyDS = 185,
    AppleFileWare = 186,

    DOS_525_SS_DD_8 = 190,
    DOS_525_SS_DD_9 = 191,
    DOS_525_DS_DD_8 = 192,
    DOS_525_DS_DD_9 = 193,
    DOS_525_HD = 194,
    DOS_35_SS_DD_8 = 195,
    DOS_35_SS_DD_9 = 196,
    DOS_35_DS_DD_8 = 197,
    DOS_35_DS_DD_9 = 198,
    DOS_35_HD = 199,
    DOS_35_ED = 200,
    DMF = 201,
    DMF_82 = 202,
    XDF_525 = 203,
    XDF_35 = 204,

    IBM23FD = 210,
    IBM33FD_128 = 211,
    IBM33FD_256 = 212,
    IBM33FD_512 = 213,
    IBM43FD_128 = 214,
    IBM43FD_256 = 215,
    IBM53FD_256 = 216,
    IBM53FD_512 = 217,
    IBM53FD_1024 = 218,

    RX01 = 220,
    RX02 = 221,
    RX03 = 222,
    RX50 = 223,

    ACORN_525_SS_SD_40 = 230,
    ACORN_525_SS_SD_80 = 231,
    ACORN_525_SS_DD_40 = 232,
    ACORN_525_SS_DD_80 = 233,
    ACORN_525_DS_DD = 234,
    ACORN_35_DS_DD = 235,
    ACORN_35_DS_HD = 236,

    ATARI_525_SD = 240,
    ATARI_525_ED = 241,
    ATARI_525_DD = 242,
    ATARI_35_SS_DD = 243,
    ATARI_35_DS_DD = 244,
    ATARI_35_SS_DD_11 = 245,
    ATARI_35_DS_DD_11 = 246,

    CBM_35_DD = 250,
    CBM_AMIGA_35_DD = 251,
    CBM_AMIGA_35_HD = 252,
    CBM_1540 = 253,
    CBM_1540_Ext = 254,
    CBM_1571 = 255,

    NEC_8_SD = 260,
    NEC_8_DD = 261,
    NEC_525_SS = 262,
    NEC_525_DS = 263,
    NEC_525_HD = 264,
    NEC_35_HD_8 = 265,
    NEC_35_HD_15 = 266,
    NEC_35_TD = 267,
    SHARP_525_9 = 268,
    SHARP_35_9 = 269,

    ECMA_99_8 = 270,
    ECMA_99_15 = 271,
    ECMA_99_26 = 272,
    ECMA_54 = 273,
    ECMA_59 = 274,
    ECMA_66 = 275,
    ECMA_69_8 = 276,
    ECMA_69_15 = 277,
    ECMA_69_26 = 278,
    ECMA_70 = 279,
    ECMA_78 = 280,
    ECMA_78_2 = 281,

    FDFORMAT_525_DD = 290,
    FDFORMAT_525_HD = 291,
    FDFORMAT_35_DD = 292,
    FDFORMAT_35_HD = 293,

    Apricot_35 = 309,

    ADR2120 = 310,
    ADR260 = 311,
    ADR30 = 312,
    ADR50 = 313,

    AIT1 = 320,
    AIT1Turbo = 321,
    AIT2 = 322,
    AIT2Turbo = 323,
    AIT3 = 324,
    AIT3Ex = 325,
    AIT3Turbo = 326,
    AIT4 = 327,
    AIT5 = 328,
    AITETurbo = 329,
    SAIT1 = 330,
    SAIT2 = 331,

    Bernoulli = 340,
    Bernoulli2 = 341,
    Ditto  = 342,
    DittoMax  = 343,
    Jaz        = 344,
    Jaz2   = 345,
    PocketZip = 346,
    REV120     = 347,
    REV35  = 348,
    REV70     = 349,
    ZIP100     = 350,
    ZIP250 = 351,
    ZIP750    = 352,
    Bernoulli35 = 353,
    Bernoulli44 = 354,
    Bernoulli65 = 355,
    Bernoulli90 = 356,
    Bernoulli105 = 357,
    Bernoulli150 = 358,
    Bernoulli230 = 359,

    CompactCassette = 360,
    Data8 = 361,
    MiniDV = 362,
    Dcas25 = 363,
    Dcas85 = 364,
    Dcas103 = 365,

    CFast = 370,
    CompactFlash = 371,
    CompactFlashType2 = 372,

    DigitalAudioTape = 380,
    DAT160 = 381,
    DAT320 = 382,
    DAT72 = 383,
    DDS1 = 384,
    DDS2 = 385,
    DDS3 = 386,
    DDS4 = 387,

    CompactTapeI = 390,
    CompactTapeII = 391,
    DECtapeII = 392,
    DLTtapeIII = 393,
    DLTtapeIIIxt = 394,
    DLTtapeIV = 395,
    DLTtapeS4 = 396,
    SDLT1 = 397,
    SDLT2 = 398,
    VStapeI = 399,

    Exatape15m = 400,
    Exatape22m = 401,
    Exatape22mAME = 402,
    Exatape28m = 403,
    Exatape40m = 404,
    Exatape45m = 405,
    Exatape54m = 406,
    Exatape75m = 407,
    Exatape76m = 408,
    Exatape80m = 409,
    Exatape106m = 410,
    Exatape160mXL = 411,
    Exatape112m = 412,
    Exatape125m = 413,
    Exatape150m = 414,
    Exatape170m = 415,
    Exatape225m = 416,

    ExpressCard34 = 420,
    ExpressCard54 = 421,
    PCCardTypeI = 422,
    PCCardTypeII = 423,
    PCCardTypeIII = 424,
    PCCardTypeIV = 425,

    EZ135 = 430,
    EZ230 = 431,
    Quest = 432,
    SparQ = 433,
    SQ100 = 434,
    SQ200 = 435,
    SQ300 = 436,
    SQ310 = 437,
    SQ327 = 438,
    SQ400 = 439,
    SQ800 = 440,
    SQ1500 = 441,
    SQ2000 = 442,
    SyJet = 443,

    FamicomGamePak = 450,
    GameBoyAdvanceGamePak = 451,
    GameBoyGamePak = 452,
    GOD = 453,
    N64DD = 454,
    N64GamePak = 455,
    NESGamePak = 456,
    Nintendo3DSGameCard = 457,
    NintendoDiskCard = 458,
    NintendoDSGameCard = 459,
    NintendoDSiGameCard = 460,
    SNESGamePak = 461,
    SNESGamePakUS = 462,
    WOD = 463,
    WUOD = 464,
    SwitchGameCard = 465,

    IBM3470 = 470,
    IBM3480 = 471,
    IBM3490 = 472,
    IBM3490E = 473,
    IBM3592 = 474,

    LTO = 480,
    LTO2 = 481,
    LTO3 = 482,
    LTO3WORM = 483,
    LTO4 = 484,
    LTO4WORM = 485,
    LTO5 = 486,
    LTO5WORM = 487,
    LTO6 = 488,
    LTO6WORM = 489,
    LTO7 = 490,
    LTO7WORM = 491,

    MemoryStick = 510,
    MemoryStickDuo = 511,
    MemoryStickMicro = 512,
    MemoryStickPro = 513,
    MemoryStickProDuo = 514,

    microSD = 520,
    miniSD = 521,
    SecureDigital = 522,

    MMC = 530,
    MMCmicro = 531,
    RSMMC = 532,
    MMCplus = 533,
    MMCmobile = 534,

    MLR1 = 540,
    MLR1SL = 541,
    MLR3 = 542,
    SLR1 = 543,
    SLR2 = 544,
    SLR3 = 545,
    SLR32 = 546,
    SLR32SL = 547,
    SLR4 = 548,
    SLR5 = 549,
    SLR5SL = 550,
    SLR6 = 551,
    SLRtape7 = 552,
    SLRtape7SL = 553,
    SLRtape24 = 554,
    SLRtape24SL = 555,
    SLRtape40 = 556,
    SLRtape50 = 557,
    SLRtape60 = 558,
    SLRtape75 = 559,
    SLRtape100 = 560,
    SLRtape140 = 561,

    QIC11 = 570,
    QIC120 = 571,
    QIC1350 = 572,
    QIC150 = 573,
    QIC24 = 574,
    QIC3010 = 575,
    QIC3020 = 576,
    QIC3080 = 577,
    QIC3095 = 578,
    QIC320 = 579,
    QIC40 = 580,
    QIC525 = 581,
    QIC80 = 582,

    STK4480 = 590,
    STK4490 = 591,
    STK9490 = 592,
    T9840A = 593,
    T9840B = 594,
    T9840C = 595,
    T9840D = 596,
    T9940A = 597,
    T9940B = 598,
    T10000A = 599,
    T10000B = 600,
    T10000C = 601,
    T10000D = 602,

    Travan = 610,
    Travan1Ex = 611,
    Travan3 = 612,
    Travan3Ex = 613,
    Travan4 = 614,
    Travan5 = 615,
    Travan7 = 616,

    VXA1 = 620,
    VXA2 = 621,
    VXA3 = 622,

    ECMA_153 = 630,
    ECMA_153_512 = 631,
    ECMA_154 = 632,
    ECMA_183_512 = 633,
    ECMA_183 = 634,
    ECMA_184_512 = 635,
    ECMA_184 = 636,
    ECMA_189 = 637,
    ECMA_190 = 638,
    ECMA_195 = 639,
    ECMA_195_512 = 640,
    ECMA_201 = 641,
    ECMA_201_ROM = 642,
    ECMA_223 = 643,
    ECMA_223_512 = 644,
    ECMA_238 = 645,
    ECMA_239 = 646,
    ECMA_260 = 647,
    ECMA_260_Double = 648,
    ECMA_280 = 649,
    ECMA_317 = 650,
    ECMA_322 = 651,
    ECMA_322_2k = 652,
    GigaMo = 653,
    GigaMo2 = 654,

    CompactFloppy = 660,
    DemiDiskette = 661,
    Floptical = 662,
    HiFD = 663,
    QuickDisk = 664,
    UHD144 = 665,
    VideoFloppy = 666,
    Wafer = 667,
    ZXMicrodrive = 668,

    BeeCard = 670,
    Borsu = 671,
    DataStore = 672,
    DIR = 673,
    DST = 674,
    DTF = 675,
    DTF2 = 676,
    Flextra3020 = 677,
    Flextra3225 = 678,
    HiTC1 = 679,
    HiTC2 = 680,
    LT1 = 681,
    MiniCard = 872,
    Orb = 683,
    Orb5 = 684,
    SmartMedia = 685,
    xD = 686,
    XQD = 687,
    DataPlay = 688,

    AppleProfile = 690,
    AppleWidget = 691,
    AppleHD20 = 692,
    PriamDataTower = 693,
    Pippin = 694,

    RA60 = 700,
    RA80 = 701,
    RA81 = 702,
    RC25 = 703,
    RD31 = 704,
    RD32 = 705,
    RD51 = 706,
    RD52 = 707,
    RD53 = 708,
    RD54 = 709,
    RK06 = 710,
    RK06_18 = 711,
    RK07 = 712,
    RK07_18 = 713,
    RM02 = 714,
    RM03 = 715,
    RM05 = 716,
    RP02 = 717,
    RP02_18 = 718,
    RP03 = 719,
    RP03_18 = 720,
    RP04 = 721,
    RP04_18 = 722,
    RP05 = 723,
    RP05_18 = 724,
    RP06 = 725,
    RP06_18 = 726,

    LS120  = 730,
    LS240  = 731,
    FD32MB = 732,
    RDX = 733,
    RDX320 = 734,

    VideoNow = 740,
    VideoNowColor = 741,
    VideoNowXp = 742,

    Bernoulli10 = 750,
    Bernoulli20 = 751,
    BernoulliBox2_20 = 752,

    KodakVerbatim3 = 760,
    KodakVerbatim6 = 761,
    KodakVerbatim12 = 762,

    ProfessionalDisc = 770,
    ProfessionalDiscDual = 771,
    ProfessionalDiscTriple = 772,
    ProfessionalDiscQuad = 773,
    PDD = 774,
    PDD_WORM = 775,
    ArchivalDisc = 776,
    ArchivalDisc2 = 777,
    ArchivalDisc3 = 779,
    ODC300R = 778,
    ODC300RE = 780,
    ODC600R = 781,
    ODC600RE = 782,
    ODC1200RE = 783,
    ODC1500R = 784,
    ODC3300R = 785,
    ODC5500R = 786,

    ECMA_322_1k   = 800,
    ECMA_322_512  = 801,
    ISO_14517     = 802,
    ISO_14517_512 = 803,
    ISO_15041_512 = 804,
    HSM650        = 805,

    MetaFloppy_Mod_I = 820,
    HF12 = 823,
    HF24 = 824,
    THOMSON_35_SS_DD   = 825,
    THOMSON_525_SS_DD  = 826,
    THOMSON_525_SS_SD  = 827,
    TRDOS_525_DS_DD    = 828,
    TRDOS_35_DS_DD     = 829,
    TRS80_525_SS_SD_35 = 830,
    TRS80_525_SS_SD_40 = 831,
    TRS80_525_SS_DD    = 832,
    TRS80_525_DS_DD    = 833,
    HP_35_SS_DD        = 834,
    HP_35_DS_DD        = 835,
    KAYPRO_525_SS_DD   = 836,
    OSBORNE_525_SS_SD  = 837,
    OSBORNE_525_SS_DD  = 838,
    KAYPRO_525_DS_DD   = 839,
    ADAM_525_SS_DD     = 840,
    ADAM_525_DS_DD     = 841,
    EMU_525_SS_SD      = 842,
    EMU_525_DS_SD      = 843,
    EMU_35_DS_SD       = 844,
    ARBURG_DATA        = 845,
    ARBURG_SYSTEM      = 846,

    AtariLynxCard        = 821,
    AtariJaguarCartridge = 822
};

enum CompressionType : u16
{
    None    = 0,
    Lzma    = 1,
    Flac    = 2,
    LzmaCst = 3,
    Zstd    = 4,
    ZstdCst = 5
};

enum DataType : u16
{
    NoData                           = 0,
    UserData                         = 1,
    CompactDiscPartialToc            = 2,
    CompactDiscSessionInfo           = 3,
    CompactDiscToc                   = 4,
    CompactDiscPma                   = 5,
    CompactDiscAtip                  = 6,
    CompactDiscLeadInCdText          = 7,
    DvdPfi                           = 8,
    DvdLeadInCmi                     = 9,
    DvdDiscKey                       = 10,
    DvdBca                           = 11,
    DvdDmi                           = 12,
    DvdMediaIdentifier               = 13,
    DvdMediaKeyBlock                 = 14,
    DvdRamDds                        = 15,
    DvdRamMediumStatus               = 16,
    DvdRamSpareArea                  = 17,
    DvdRRmd                          = 18,
    DvdRPrerecordedInfo              = 19,
    DvdRMediaIdentifier              = 20,
    DvdRPfi                          = 21,
    DvdAdip                          = 22,
    HdDvdCpi                         = 23,
    HdDvdMediumStatus                = 24,
    DvdDlLayerCapacity               = 25,
    DvdDlMiddleZoneAddress           = 26,
    DvdDlJumpIntervalSize            = 27,
    DvdDlManualLayerJumpLba          = 28,
    BlurayDi                         = 29,
    BlurayBca                        = 30,
    BlurayDds                        = 31,
    BlurayCartridgeStatus            = 32,
    BluraySpareArea                  = 33,
    AacsVolumeIdentifier             = 34,
    AacsSerialNumber                 = 35,
    AacsMediaIdentifier              = 36,
    AacsMediaKeyBlock                = 37,
    AacsDataKeys                     = 38,
    AacsLbaExtents                   = 39,
    CprmMediaKeyBlock                = 40,
    HybridRecognizedLayers           = 41,
    ScsiMmcWriteProtection           = 42,
    ScsiMmcDiscInformation           = 43,
    ScsiMmcTrackResourcesInformation = 44,
    ScsiMmcPowResourcesInformation   = 45,
    ScsiInquiry                      = 46,
    ScsiModePage2A                   = 47,
    AtaIdentify                      = 48,
    AtapiIdentify                    = 49,
    PcmciaCis                        = 50,
    SecureDigitalCid                 = 51,
    SecureDigitalCsd                 = 52,
    SecureDigitalScr                 = 53,
    SecureDigitalOcr                 = 54,
    MultiMediaCardCid                = 55,
    MultiMediaCardCsd                = 56,
    MultiMediaCardOcr                = 57,
    MultiMediaCardExtendedCsd        = 58,
    XboxSecuritySector               = 59,
    FloppyLeadOut                    = 60,
    DvdDiscControlBlock              = 61,
    CompactDiscFirstTrackPregap      = 62,
    CompactDiscLeadOut               = 63,
    ScsiModeSense6                   = 64,
    ScsiModeSense10                  = 65,
    UsbDescriptors                   = 66,
    XboxDmi                          = 67,
    XboxPfi                          = 68,
    CdSectorPrefix                   = 69,
    CdSectorSuffix                   = 70,
    CdSectorSubchannel               = 71,
    AppleProfileTag                  = 72,
    AppleSonyTag                     = 73,
    PriamDataTowerTag                = 74,
    CompactDiscMediaCatalogueNumber  = 75,
    CdSectorPrefixCorrected          = 76,
    CdSectorSuffixCorrected          = 77,
    CompactDiscMode2Subheader        = 78,
    CompactDiscLeadIn                = 79,
    DecryptedDVDDiscKey              = 80,
    DVD_CPI_MAI                      = 81,
    DecryptedDVDTitleKey             = 82,
    DvdSectorId                      = 83,
    DvdSectorIed                     = 84,
    DvdSectorEdc                     = 85,
    DvdSectorEccPi                   = 86,
    DvdEccBlockPo                    = 87,
    DvdPfi2ndLayer                   = 88,
    FluxData                         = 89,
    BitstreamData                    = 90,
    FloppyWriteProtect               = 91,
    WiiUDiscKey                      = 92,
    Ps3DiscKey                       = 93,
    Ps3Data1                         = 94,
    Ps3Data2                         = 95,
    Ps3Pic                           = 96,
    Ps3EncryptionMap                 = 97,
    WiiUPartitionKeyMap              = 98,
    WiiPartitionKeyMap               = 99,
    NgcwJunkMap                      = 100,
    AacsMediaKey                     = 101,
    AacsVolumeUniqueKey              = 102,
    BdSectorEdc                      = 103,
    ErasureParity                    = 104,
    ErasureParityDdt                 = 105,
    ErasureParityDdtPrimary          = 106,
    ErasureParityMeta                = 107,
    ErasureParityIndex               = 108,
    MiniDiscType                     = 109,
    MiniDiscDefectList               = 110,
    MiniDiscUtoc                     = 111,
    MiniDiscPtoc                     = 112,
    AppleWidgetTag                   = 113,
    FloppyAddressMark                = 114,
    FloppyDataMark                   = 115,
    FloppyDataChecksum               = 116,
    AmigaSectorLabel                 = 117,
    AppleIIVolume                    = 118,
    CommodoreDiskId                  = 119,
    FloppyWeakMask                   = 120
};

enum BlockType : u32
{
    DataBlock                    = 0x4B4C4244,
    DeDuplicationTable           = 0x2A544444,
    DeDuplicationTable2          = 0x32544444,
    Index                        = 0x58444E49,
    Index2                       = 0x32584449,
    Index3                       = 0x33584449,
    GeometryBlock                = 0x4D4F4547,
    MetadataBlock                = 0x4154454D,
    TracksBlock                  = 0x534B5254,
    CicmBlock                    = 0x4D434943,
    ChecksumBlock                = 0x4D534B43,
    DataPositionMeasurementBlock = 0x2A4D5044,
    SnapshotBlock                = 0x50414E53,
    ParentBlock                  = 0x50524E54,
    DumpHardwareBlock            = 0x2A504D44,
    DumpHardwareTracksBlock      = 0x54504D44,
    TapePartitionBlock           = 0x54425054,
    TapeFileBlock                = 0x454C4654,
    TwinSectorTable              = 0x42545754,
    TrackLayoutBlock             = 0x594C4B54,
    CompactDiscIndexesBlock      = 0x58494443,
    FluxDataBlock                = 0x58554C46,
    DataStreamPayloadBlock       = 0x4C505344,
    BitstreamDataBlock           = 0x53544942,
    JsonMetadataBlock            = 0x444D534A,
    ErasureCodingMapBlock        = 0x424D4345
};

enum FloppyDriveType : u8
{
    Unknown          = 0,
    TwoInch          = 1,
    TwoAndHalfInch   = 2,
    ThreeInch        = 3,
    ThreeAndQuarter  = 4,
    ThreeAndHalf     = 5,
    FourInch         = 6,
    FiveAndQuarter   = 7,
    EightInch        = 8
};

enum TrackType : u8
{
    Audio           = 0,
    Data            = 1,
    CdMode1         = 2,
    CdMode2Formless = 3,
    CdMode2Form1    = 4,
    CdMode2Form2    = 5
};

enum ChecksumAlgorithm : u8
{
    Invalid = 0,
    Md5     = 1,
    Sha1    = 2,
    Sha256  = 3,
    SpamSum = 4,
    Blake3  = 5
};

using Index;

bitfield FeaturesCompatibleRo
{
    erasureCoding : 1;
    twinSectors   : 1;
    trackLayout   : 1;
    reserved      : 61;
};

struct AaruHeader
{
    char            identifier[8];

    // Skip application name
    $ = 0x48;

    u8              imageMajorVersion;
    u8              imageMinorVersion;

    // Go back to read application name
    $ = 0x08;

    if(imageMajorVersion >= 2)
        char        application[64];
    else
        char16      application[32];

    // Move to after image version
    $ = 0x4A;

    u8              applicationMajorVersion;
    u8              applicationMinorVersion;
    MediaType       mediaType;
    Index          *indexOffset : u64;
    type::FILETIME  creationTime;
    type::FILETIME  lastWrittenTime;

    if(imageMajorVersion >= 2)
    {
        type::GUID  guid;
        u8          blockAlignmentShift;
        u16         biggestSectorSize;
        u64         featureCompatible;
        FeaturesCompatibleRo featureCompatibleRo;
        u64         featureIncompatible;
    }
};

struct DdtHeader
{
    BlockType       identifier;
    DataType        type;
    CompressionType compression;
    u8              shift;
    u64             entries;
    type::Size<u64> cmpLength;
    type::Size<u64> length;
    type::Hex<u64>  cmpCrc64;
    type::Hex<u64>  crc64;

    // TODO: Decompress ?
    if(compression == CompressionType::None)
        u64 ddt[entries];
    else
        u8  data[cmpLength];
};

struct DdtHeader2
{
    /**Identifier, <see cref="BlockType.DeDuplicationTable" /> */
    BlockType  identifier;
    /**Type of data pointed by this DDT */
    DataType  type;
    /**Compression algorithm used to compress the DDT */
    CompressionType  compression;
    /**How many levels of subtables are present */
    u8 levels;
    /**Which level this table belongs to */
    u8 tableLevel;
    /**Pointer to absolute byte offset in file where the previous level table is located */
    u64 previousLevelOffset;
    /**Negative displacement of LBAs */
    u32  negative;
    /**Number of blocks in media */
    u64  blocks;
    /**Positive overflow displacement of LBAs */
    u32  overflow;
    /**First LBA contained in this table */
    u64  start;
    /**Block alignment boundaries */
    u8  blockAlignmentShift;
    /**Data shift */
    u8  dataShift;
    /**Table shift */
    u8  tableShift;
    /**Entries in this table */
    u64 entries;
    /**Compressed length for the DDT */
    type::Size<u64> cmpLength;
    /**Uncompressed length for the DDT */
    type::Size<u64> length;
    /**CRC64-ECMA of the compressed DDT */
    type::Hex<u64> cmpCrc64;
    /**CRC64-ECMA of the uncompressed DDT */
    type::Hex<u64> crc64;

    // TODO: Decompress ?
    if(compression == CompressionType::None)
        u64 ddt[entries];
    else
        u8  data[cmpLength];
};


struct BlockHeader
{
    BlockType       identifier;
    DataType        type;
    CompressionType compression;
    type::Size<u32> sectorSize;
    type::Size<u32> cmpLength;
    type::Size<u32> length;
    type::Hex<u64>  cmpCrc64;
    type::Hex<u64>  crc64;

    // Makes parsing terribly slow
    // u8 data[cmpLength];
};

struct GeometryBlock
{
    BlockType identifier;
    u32       cylinders;
    u32       heads;
    u32       sectorsPerTrack;
};

struct MetadataBlock
{
    u64 blockStart = $;

    BlockType       identifier;
    type::Size<u32> blockSize;
    s32             mediaSequence;
    s32             lastMediaSequence;
    u32             creatorOffset;
    u32             creatorLength;
    u32             commentsOffset;
    u32             commentsLength;
    u32             mediaTitleOffset;
    u32             mediaTitleLength;
    u32             mediaManufacturerOffset;
    u32             mediaManufacturerLength;
    u32             mediaModelOffset;
    u32             mediaModelLength;
    u32             mediaSerialNumberOffset;
    u32             mediaSerialNumberLength;
    u32             mediaBarcodeOffset;
    u32             mediaBarcodeLength;
    u32             mediaPartNumberOffset;
    u32             mediaPartNumberLength;
    u32             driveManufacturerOffset;
    u32             driveManufacturerLength;
    u32             driveModelOffset;
    u32             driveModelLength;
    u32             driveSerialNumberOffset;
    u32             driveSerialNumberLength;
    u32             driveFirmwareRevisionOffset;
    u32             driveFirmwareRevisionLength;

    if(creatorOffset > 0)
        char16 creator[creatorLength / 2] @ blockStart + creatorOffset;

    if(commentsOffset > 0)
        char16 comments[commentsLength / 2] @ blockStart + commentsOffset;

    if(mediaTitleOffset > 0)
        char16 mediaTitle[mediaTitleLength / 2] @ blockStart + mediaTitleOffset;

    if(mediaManufacturerOffset > 0)
        char16 mediaManufacturer[mediaManufacturerLength / 2] @ blockStart + mediaManufacturerOffset;

    if(mediaModelOffset > 0)
        char16 mediaModel[mediaModelLength / 2] @ blockStart + mediaModelOffset;

    if(mediaSerialNumberOffset > 0)
        char16 mediaSerialNumber[mediaSerialNumberLength / 2] @ blockStart + mediaSerialNumberOffset;

    if(mediaBarcodeOffset > 0)
        char16 mediaBarcode[mediaBarcodeLength / 2] @ blockStart + mediaBarcodeOffset;

    if(mediaPartNumberOffset > 0)
        char16 mediaPartNumber[mediaPartNumberLength / 2] @ blockStart + mediaPartNumberOffset;

    if(driveManufacturerOffset > 0)
        char16 driveManufacturer[driveManufacturerLength / 2] @ blockStart + driveManufacturerOffset;

    if(driveModelOffset > 0)
        char16 driveModel[driveModelLength / 2] @ blockStart + driveModelOffset;

    if(driveSerialNumberOffset > 0)
        char16 driveSerialNumber[driveSerialNumberLength / 2] @ blockStart + driveSerialNumberOffset;

    if(driveFirmwareRevisionOffset > 0)
        char16 driveFirmwareRevision[driveFirmwareRevisionLength / 2] @ blockStart + driveFirmwareRevisionOffset;
};

struct TrackEntry
{
    u8        sequence;
    TrackType type;
    s64       start;
    s64       end;
    s64       pregap;
    u8        session;
    char      isrc[13];
    u8        flags;
};

struct TracksHeader
{
    BlockType      identifier;
    u16            entries;
    type::Hex<u64> crc64;
    TrackEntry     tracks[entries];
};

struct CicmMetadataBlock
{
    BlockType       identifier;
    type::Size<u32> length;

    #ifdef __IMHEX__
        u8 xml[length];
        hex::core::add_virtual_file("metadata.xml", xml);
    #endif
    #ifndef __IMHEX__
        char xml[length];
    #endif
};

struct JsonMetadataBlock
{
    BlockType       identifier;
    type::Size<u32> length;

    #ifdef __IMHEX__
        u8 json[length];
        hex::core::add_virtual_file("metadata.json", json);
    #endif
    #ifndef __IMHEX__
        char json[length];
    #endif
};

struct DumpHardwareExtent
{
    u64 start;
    u64 end;
};

struct DumpHardwareEntry
{
    type::Size<u32>     manufacturerLength;
    type::Size<u32>     modelLength;
    type::Size<u32>     revisionLength;
    type::Size<u32>     firmwareLength;
    type::Size<u32>     serialLength;
    type::Size<u32>     softwareNameLength;
    type::Size<u32>     softwareVersionLength;
    type::Size<u32>     softwareOperatingSystemLength;
    u32                 extentCount;
    char                manufacturer[manufacturerLength];
    char                model[modelLength];
    char                revision[revisionLength];
    char                firmware[firmwareLength];
    char                serial[serialLength];
    char                softwareName[softwareNameLength];
    char                softwareVersion[softwareVersionLength];
    char                softwareOperatingSystem[softwareOperatingSystemLength];
    DumpHardwareExtent  extents[extentCount];
};

struct DumpHardwareHeader
{
    BlockType         identifier;
    u16               entries;
    type::Size<u32>   length;
    type::Hex<u64>    crc64;
    DumpHardwareEntry dumpHardware[entries];
};

struct DumpTrackExtent
{
    u32 startHead;
    u32 endHead;
    u16 startCylinder;
    u16 endCylinder;
    u8  startSubtrack;
    u8  endSubtrack;
};

struct DumpHardwareTracksEntry
{
    FloppyDriveType driveType;
    u32             extentCount;
    DumpTrackExtent extents[extentCount];
};

struct DumpHardwareTracksHeader
{
    BlockType               identifier;
    u16                     entries;
    type::Size<u32>         length;
    type::Hex<u64>          crc64;
    DumpHardwareTracksEntry dumpHardwareTracks[entries];
};

struct ChecksumEntry
{
    ChecksumAlgorithm type;
    type::Size<u32>   length;

    if(type == ChecksumAlgorithm::SpamSum)
        char          checksum[length];
    else
        type::Hex<u8> checksum[length];
};

struct ChecksumHeader
{
    BlockType       identifier;
    type::Size<u32> length;
    u8              entries;
    ChecksumEntry   checksums[entries];
};

struct TapeFileEntry
{
    u32 file;
    u8  partition;
    u64 first_block;
    u64 last_block;
};

struct TapeFileHeader
{
    BlockType       identifier;
    u32             entries;
    type::Size<u64> length;
    type::Hex<u64>  crc64;
    TapeFileEntry   files[entries];
};

struct TapePartitionEntry
{
    u8  number;
    u64 first_block;
    u64 last_block;
};

struct TapePartitionHeader
{
    BlockType          identifier;
    u8                 entries;
    type::Size<u64>    length;
    type::Hex<u64>     crc64;
    TapePartitionEntry partitions[entries];
};

struct DpmEntry
{
    u64 lba;
    u64 angle;
    u8  status;
};

struct DpmCalibration
{
    u64 lba;
    u64 rotation_period;
    u64 sectors_per_turn_x1000;
};

struct DpmHeader
{
    BlockType       identifier;
    u32             entries;
    u32             calibrations;
    u32             nominal_spacing;
    u16             timing_unit;
    u16             speed;
    u8              layer_ends;
    u8              flags;
    u16             reserved;
    type::Size<u64> length;
    type::Hex<u64>  crc64;
    u64             layer_end[layer_ends];
    DpmEntry        dpm_entries[entries];
    DpmCalibration  dpm_calibrations[calibrations];
};

enum TwinComponentKind : u8
{
    Pointer = 0,
    Inline  = 1
};

struct TwinComponentDescriptor
{
    DataType          dataType;
    TwinComponentKind kind;
    u8                reserved;
    type::Size<u32>   size;
};

struct TwinSectorGroup
{
    u64 sector;
    u32 first;
    u16 count;
    u8  twin0Status;
    u8  reserved;
};

struct TwinInstanceRecord<auto recordSize>
{
    type::Hex<u32> present;
    u32            reserved;
    u8             values[recordSize - 8];
};

struct TwinSectorTable
{
    BlockType       identifier;
    CompressionType compression;
    u8              blockAlignmentShift;
    u8              dataShift;
    u8              components;
    u8              reserved[3];
    type::Size<u32> recordSize;
    u32             groups;
    u64             instances;
    type::Size<u64> cmpLength;
    type::Size<u64> length;
    type::Hex<u64>  cmpCrc64;
    type::Hex<u64>  crc64;

    if(compression == CompressionType::None)
    {
        TwinComponentDescriptor        descriptors[components];
        TwinSectorGroup                twinGroups[groups];
        TwinInstanceRecord<recordSize> records[instances];
    }
    else
        u8 payload[cmpLength];
};

enum FloppyEncoding : u16
{
    Unknown      = 0,
    Fm           = 1,
    Mfm          = 2,
    AmigaMfm     = 3,
    M2fmIntel    = 4,
    M2fmDec      = 5,
    AppleGcr53   = 6,
    AppleGcr62   = 7,
    SonyGcr      = 8,
    CommodoreGcr = 9,
    VictorGcr    = 10,
    BrotherGcr   = 11,
    EmuFm        = 12,
    ArburgSys    = 13,
    ArburgData   = 14,
    Mixed        = 15
};

enum FloppyMappingRegion : u8
{
    User     = 0,
    Overflow = 1
};

enum FloppyTrackOrder : u8
{
    Interleaved     = 0,
    SidesSequential = 1,
    SidesSerpentine = 2
};

// Positions 0xFFFF of a sector skew table are holes: sector IDs the format does not have
bitfield FloppyMappingFlags
{
    anyIdCylinder     : 1;
    anyIdHead         : 1;
    doubleStep        : 1;
    pieces            : 1;
    stream            : 1;
    idCylinderFromOne : 1;
    idCylinderIsTrack : 1;
    noIdFields        : 1;
};

enum FloppyPieceKind : u8
{
    Sector = 0,
    Alias  = 1
};

bitfield FloppyTrackFlags
{
    complete     : 1;
    unformatted  : 1;
    mapped       : 1;
    longTrack    : 1;
    logicalOrder : 1;
    hardSectored : 1;
    reserved     : 10;
};

bitfield FloppySectorFlags
{
    deletedMark    : 1;
    idCrcError     : 1;
    dataCrcError   : 1;
    noDataField    : 1;
    noIdField      : 1;
    weak           : 1;
    idMismatch     : 1;
    noSizeCode     : 1;
    dataWrapsIndex : 1;
    reserved       : 7;
};

struct TrackLayoutMapping
{
    u64                 firstLba;
    type::Size<u32>     sectorSize;
    u16                 firstCylinder;
    u16                 lastCylinder;
    u8                  firstHead;
    u8                  lastHead;
    u16                 sectorsPerTrack;
    u16                 firstSectorId;
    FloppyMappingRegion region;
    FloppyTrackOrder    order;
    u8                  sizeCode;
    u8                  skewTable;
    FloppyMappingFlags  flags;
    u8                  reserved0;
    u16                 streamBytes;
    u16                 reserved1;
};

struct TrackLayoutSkewTable
{
    u16 entries;
    u16 reserved0;
    u32 reserved1;
    u16 positions[(entries + 3) & ~3];
};

struct TrackLayoutPiece
{
    FloppyPieceKind kind;
    u8              head;
    type::Hex<u16>  sectorId;
    u8              sizeCode;
    u8              skip;
    u16             firstPosition;
    u16             count;
    u16             source;
};

struct TrackLayoutPieceTable
{
    u16              entries;
    u16              reserved0;
    u32              reserved1;
    TrackLayoutPiece pieces[(entries + 1) & ~1];
};

struct TrackLayoutFiller
{
    u64 sector;
    u64 filler;
};

struct TrackLayoutFillerTable
{
    u32               entries;
    u32               reserved;
    TrackLayoutFiller fillers[entries];
};

struct TrackLayoutTrack
{
    u64              firstSector;
    u32              head;
    u16              track;
    u8               subtrack;
    u8               reserved0;
    FloppyEncoding   encoding;
    FloppyTrackFlags flags;
    u16              sectorCount;
    u16              dataRateKbps;
    u16              rpm;
    u16              reserved1;
    u32              reserved2;
};

struct TrackLayoutSector
{
    u64               ddtIndex;
    u32               bitOffset;
    u32               dataBitOffset;
    u16               idCylinder;
    type::Hex<u16>    idSector;
    u16               twinIndex;
    FloppySectorFlags flags;
    u8                idHead;
    u8                idSizeCode;
    type::Hex<u8>     idFormat;
    u8                reserved0;
    FloppyEncoding    encoding;
    u16               dataOnMedium;
};

struct TrackLayoutBlock
{
    BlockType       identifier;
    CompressionType compression;
    u8              mappings;
    u8              skewTables;
    u32             tracks;
    u8              pieceTables;
    u8              fillerTables;
    u16             reserved3;
    u64             sectors;
    type::Size<u64> cmpLength;
    type::Size<u64> length;
    type::Hex<u64>  cmpCrc64;
    type::Hex<u64>  crc64;

    if(compression == CompressionType::None)
    {
        TrackLayoutMapping trackMappings[mappings];
        TrackLayoutTrack   trackEntries[tracks];
        TrackLayoutSector  sectorEntries[sectors];
        TrackLayoutSkewTable skewTableEntries[skewTables];
        TrackLayoutPieceTable pieceTableEntries[pieceTables];
        TrackLayoutFillerTable fillerTableEntries[fillerTables];
    }
    else
        u8 payload[cmpLength];
};

struct CompactDiscIndexEntry
{
    u16 track;
    u16 index;
    u32 lba;
};

struct CompactDiscIndexesBlock
{
    BlockType             identifier;
    u16                   entries;
    u64                   length;
    type::Hex<u64>        crc64;
    CompactDiscIndexEntry indexes[entries];
};

struct FluxEntry
{
    u32 head;
    u16 track;
    u8  subtrack;
    u32 captureIndex;
    u64 indexResolution;
    u64 dataResolution;
    u64 indexOffset;
    u64 payloadOffset;
};

struct FluxHeader
{
    BlockType identifier;
    u16       entries;
    u8        blockAlignmentShift;
    u64       crc64;
};

struct FluxDataBlock
{
    FluxHeader  header;
    FluxEntry   entries[header.entries];
};

struct BitstreamEntry
{
    u32 head;
    u16 track;
    u8  subtrack;
    u8  construction;
    u16 encoding;
    u16 flags;
    u32 bitLength;
    u64 nominalCellTime;
    u32 writeSplice;
    u16 indexCount;
    u16 agreement;
    u32 cellRunCount;
    u32 sourceCount;
    u32 provenance;
    u64 payloadOffset;
};

struct BitstreamHeader
{
    BlockType identifier;
    u32       entries;
    u8        blockAlignmentShift;
    u32       provenanceLength;
    u64       crc64;
};

struct BitstreamDataBlock
{
    BitstreamHeader header;
    BitstreamEntry  entries[header.entries];
    char            provenance[header.provenanceLength];
};

struct DataStreamPayloadHeader
{
    BlockType       identifier;
    u16             dataType;
    u16             compression;
    u32             cmpLength;
    u32             length;
    u64             cmpCrc64;
    u64             crc64;
};

struct DataStreamPayloadBlock
{
    DataStreamPayloadHeader header;
    u8                payload[header.cmpLength];
};

// ---- Erasure Coding Structures ----

enum ErasureCodingAlgorithm : u8
{
    XOR            = 0,
    RsVandermonde  = 1
};

enum ErasureCodingGroupType : u8
{
    Data         = 0,
    DdtSecondary = 1,
    DdtPrimary   = 2,
    Metadata     = 3,
    IndexGroup   = 4
};

struct StripeDataBlockEntry
{
    u64 offset;
    u32 onDiskSize;
    u64 shardCrc64;
};

struct StripeParityBlockEntry
{
    u64 offset;
};

struct StripeGroupDescriptor
{
    ErasureCodingGroupType groupType;
    u16 K;
    u16 M;
    u32 shardSize;
    u32 stripeCount;
    u16 interleaveDepth;
};

struct ErasureCodingMapHeader
{
    BlockType                identifier;
    ErasureCodingAlgorithm   algorithm;
    u8                       stripeGroupCount;
    CompressionType          compression;
    u64                      cmpLength;
    u64                      length;
    u64                      cmpCrc64;
    u64                      crc64;
    u8                       payload[cmpLength];
};

struct AaruRecoveryFooter
{
    u64         ecmbOffset;
    u64         ecmbLength;
    u64         headerCrc64;
    u8          backupHeader[147]; // Raw AaruHeaderV2 bytes (NOT the parsed struct)
    u64         footerMagic;
};

using Index;

struct IndexEntry
{
    BlockType blockType;
    DataType    dataType;

    match(blockType)
    {
        (BlockType::DataBlock):                    BlockHeader             *dataBlock           : u64 [[inline]];
        (BlockType::DeDuplicationTable):           DdtHeader               *deduplicationTable  : u64 [[inline]];
        (BlockType::DeDuplicationTable2):          DdtHeader2              *deduplicationTable2 : u64 [[inline]];
        (BlockType::GeometryBlock):                GeometryBlock           *geometry            : u64 [[inline]];
        (BlockType::MetadataBlock):                MetadataBlock           *metadata            : u64 [[inline]];
        (BlockType::TracksBlock):                  TracksHeader            *tracks              : u64 [[inline]];
        (BlockType::CicmBlock):                    CicmMetadataBlock       *metadata            : u64 [[inline]];
        (BlockType::JsonMetadataBlock):            JsonMetadataBlock       *metadata            : u64 [[inline]];
        (BlockType::ChecksumBlock):                ChecksumHeader          *checksums           : u64 [[inline]];
        (BlockType::DumpHardwareBlock):            DumpHardwareHeader      *dumpHardware        : u64 [[inline]];
        (BlockType::DumpHardwareTracksBlock):      DumpHardwareTracksHeader *dumpHardwareTracks : u64 [[inline]];
        (BlockType::TapeFileBlock):                TapeFileHeader          *tapeFiles           : u64 [[inline]];
        (BlockType::TapePartitionBlock):           TapePartitionHeader     *tapePartitions      : u64 [[inline]];
        (BlockType::DataPositionMeasurementBlock): DpmHeader               *dpm                 : u64 [[inline]];
        (BlockType::CompactDiscIndexesBlock):      CompactDiscIndexesBlock *compactDiscIndexes  : u64 [[inline]];
        (BlockType::Index3):                       Index                   *index               : u64 [[inline]];
        (BlockType::FluxDataBlock):                FluxDataBlock           *fluxData            : u64 [[inline]];
        (BlockType::BitstreamDataBlock):           BitstreamDataBlock      *bitstreamData       : u64 [[inline]];
        (BlockType::DataStreamPayloadBlock):       DataStreamPayloadBlock  *dataStreamPayload   : u64 [[inline]];
        (BlockType::TwinSectorTable):              TwinSectorTable         *twinSectors         : u64 [[inline]];
        (BlockType::TrackLayoutBlock):             TrackLayoutBlock        *trackLayout         : u64 [[inline]];
        (_):                                       BlockType               *offset              : u64 [[inline]];
    }
};

struct Index
{
    BlockType identifier;

    if(identifier == BlockType::Index)
        u16 entries;
    else if(identifier == BlockType::Index2 || identifier == BlockType::Index3)
        u64 entries;
    else
        return;

    type::Hex<u64> crc64;
    if(identifier == BlockType::Index3)
        u64 previous;
    IndexEntry items[entries];
};

AaruHeader header @ 0x00;

if(header.identifier != DIC_MAGIC && header.identifier != AARU_MAGIC)
    std::error("Incorrect signature!");

// Parse recovery footer at EOF (if present)
// The footer is the last 179 bytes of the file
u64 fileSize = std::mem::size();
if(fileSize >= 179)
{
    u64 footerMagicPos = fileSize - 8;
    u64 footerMagic = std::mem::read_unsigned(footerMagicPos, 8);
    if(footerMagic == 0x52464D4345525641) // "AVRECMFR"
    {
        AaruRecoveryFooter recoveryFooter @ (fileSize - 179);

        // Parse the ECMB at the offset recorded in the recovery footer
        // (ECMB is NOT in the index due to chicken-egg: index itself needs recovery)
        u64 ecmbOff = std::mem::read_unsigned(fileSize - 179, 8);
        if(ecmbOff > 0 && ecmbOff < fileSize)
        {
            ErasureCodingMapHeader ecmb @ ecmbOff;
        }
    }
}