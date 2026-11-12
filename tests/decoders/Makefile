# Host bench of the decoder plug-ins (see test_dec.c)
R    = ../..
DEC  = $(R)/openrtx/src/protocols/DECODERS
SAR  = $(R)/openrtx/src/protocols/SARSAT
INC  = -I$(R)/openrtx/include -Istub
CFLAGS   = -O2 -g -Wall -Wno-unused-function -DSARSAT_QUIET_DECODER $(INC)
CXXFLAGS = $(CFLAGS)
CSRC = test_dec.c $(DEC)/declog.c $(DEC)/ismscan.c $(DEC)/decoders.c $(DEC)/dec_sarsat.c $(DEC)/dec_aprs.c \
       $(DEC)/dec_pocsag.c $(DEC)/dec_sonde.c $(DEC)/dec_ism.c \
       $(DEC)/aprs_rx.c $(DEC)/aprs_parse.c $(DEC)/pocsag.c $(DEC)/ookpulse.c \
       $(DEC)/sonde_demod.c $(DEC)/sonde_sync.c $(DEC)/sonde_rs41.c $(DEC)/sonde_m10.c \
       $(SAR)/sarsat_engine.c $(SAR)/sarsat_decoder.c $(SAR)/audio_slicer.c \
       $(SAR)/dec406_v1g.c $(SAR)/country_codes.c $(SAR)/display_min.c
CXXSRC = $(DEC)/dec_sstv.cpp $(DEC)/sstv_decoder.cpp $(DEC)/half_band_filter2.cpp $(DEC)/cordic.cpp

test_dec: $(CSRC) $(CXXSRC) stub/interfaces/delays.h
	$(CC) $(CFLAGS) -c $(CSRC)
	$(CXX) $(CXXFLAGS) -c $(CXXSRC)
	$(CXX) -o $@ *.o -lm -lpthread
	rm -f *.o

clean:
	rm -f test_dec *.o sstv_out.ppm
