# Τι λέει το SDX55 στο router για το ακουστικό

Μετρήσεις στις 25/12/2026 με το `hh500v-sdx monitor`, σε HH500V με OpenWrt.

## Ερώτημα

Μαθαίνει το router πότε σηκώνεται το ακουστικό στη θύρα RJ11; Αν ναι, ο driver θα
μπορούσε να αντιδράσει, για παράδειγμα με τόνο επιλογής.

## Δοκιμή

1. Τρία σηκώματα των 10 δευτερολέπτων, χωρίς πλήκτρα. Έγινε δύο φορές.
2. Δοκιμή ελέγχου: σήκωμα και κλήση στο `*43`, το τοπικό τεστ ηχούς του Asterisk.

Καταγράφονταν μαζί οι ειδοποιήσεις φωνής QMI (και οι 13 εγγραφές), οι αλλαγές
υπηρεσιών QRTR, οι δύο θύρες AT και το SIP στο `mhi_swip0`. Στη δεύτερη δοκιμή
μετρήθηκαν και τα interrupts του MHI και του USB, μία φορά το δευτερόλεπτο.

## Αποτέλεσμα

| Πηγή | Τρία σηκώματα | Κλήση στο `*43` |
|---|---|---|
| QMI φωνής | τίποτα | τίποτα |
| QRTR | τίποτα | τίποτα |
| AT | τίποτα | `CONNECT` στην απάντηση, `NO CARRIER` στο κλείσιμο |
| SIP | μόνο περιοδικά `OPTIONS` και `REGISTER` | `INVITE` έως `BYE` |
| Interrupts MHI και USB | μόνο ο σταθερός ρυθμός ηρεμίας | περίπου 50 το δευτερόλεπτο |

**Συμπέρασμα:** σε αυτές τις δοκιμές το SDX55 δεν ειδοποίησε το router για το
σήκωμα. Το router μαθαίνει για την κλήση μόνο αφού πληκτρολογηθεί αριθμός.

## Τι ακούγεται χωρίς πληκτρολόγηση

Όπως το περιέγραψε ο χρήστης: 2 έως 3 δευτερόλεπτα ησυχία, 6 έως 7 δευτερόλεπτα
γρήγορα μπιπ, μετά πλήρης ησυχία. Αφού στο διάστημα αυτό δεν υπάρχει κλήση προς το
Asterisk, οι ήχοι παράγονται μέσα στο SDX55.

## Τι σημαίνει για τον driver

- Ο τόνος επιλογής δεν μπορεί να παιχτεί από το router στο σήκωμα.
- Οι γραμμές `CONNECT` και `NO CARRIER` δίνουν στον driver την κατάσταση της κλήσης.

## Όρια

- Οι χρόνοι των σηκωμάτων δεν σημειώθηκαν με ρολόι.
- Το συμπέρασμα αφορά όσα στέλνει μόνο του το modem. Δεν αποκλείει κατάσταση που θα
  φαινόταν μόνο αν τη ρωτούσαμε με άγνωστη ή μη τεκμηριωμένη εντολή.
- Οι εισερχόμενες κλήσεις δεν δοκιμάστηκαν.

## English summary

Lifting the handset produced no QMI voice indication, QRTR change, AT line, SIP message
or extra MHI/USB interrupt. A control call to a local echo test showed up in SIP, in the
interrupt counters and on the AT port (`CONNECT`, `NO CARRIER`). The router therefore
cannot play a dial tone on off-hook using anything the modem reports by itself.

## Ενημέρωση 25/12 (απόγευμα): WP5 — χάρτης ρυθμίσεων και οριστικό για τον τόνο

**Εισερχόμενες κλήσεις:** ο χρήστης επιβεβαίωσε ότι το τηλέφωνο **χτυπάει κανονικά και
περιοδικά** (όχι μία φορά). Το ανοιχτό θέμα των εισερχομένων έκλεισε.

**Τόνος επιλογής — οριστικό, με απόδειξη από το ζωντανό modem.** Ζητήθηκε από τη modem
ολόκληρη η λίστα εντολών (`AT$QCCLAC`): είναι το γενικό σετ της Qualcomm και **δεν
περιέχει καμία** εντολή τόνου, κουδουνισμού, χώρας ή περιοχής. Στοχευμένες δοκιμές
(read-only) έδωσαν `ERROR`: `AT+GCI` (country of installation), `AT+CRSL` (ringer sound
level), `AT+CALM` (alert sound mode). Το `AT+ZVOICETYPE=?` δίνει `((0/1),(0/1))` — μόνο
VoLTE/VoIP, καμία σχέση με τόνους. Στο εργοστασιακό firmware επίσης δεν υπάρχει εντολή
τόνου/χώρας για τη φωνή. Μαζί με το ότι το DIAG είναι κλειδωμένο και το secure boot δεν
επιτρέπει τροποποιημένο firmware, **ο τόνος επιλογής δεν ελέγχεται από καμία διαθέσιμη
διεπαφή**. Παράγεται μέσα στο modem από τη ρύθμιση περιοχής (NV), που δεν είναι
προσβάσιμη. Κλειστό θέμα από αυτόν τον δρόμο.

**Τι μπορεί να ρυθμίσει μόνιμα ο driver (allow list, μέσω AT, re-apply από το router):**

| Ρύθμιση | Τι κάνει |
|---|---|
| `ZVOICETYPE` | ενεργοποίηση VoLTE / VoIP (δύο δυαδικά, π.χ. `0,1`) |
| `ZCIDMODE` | τρόπος αναγνώρισης καλούντος (caller ID) |
| `ZSIPSRV` | SIP server της γραμμής |
| `ZSIPACC` | SIP λογαριασμός (περιέχει κωδικό — μασκάρεται πάντα) |
| `ZSIPRULE` | κανόνας prefix/suffix κλήσης |

Αυτές μένουν μόνιμες μέσω του WP4: UCI `hh500v_voice` + daemon που ξαναεφαρμόζει σε κάθε
boot και επανασύνδεση (επιβεβαιωμένο: apply + readback, αυτόματη εκκίνηση, επανάληψη
μέχρι να είναι έτοιμη η θύρα AT). QMI-based apply δεν χρειάζεται προς το παρόν (όλες οι
ρυθμίσεις είναι AT)· μένει για όταν προκύψει ρύθμιση που το απαιτεί.

### English summary (update)
Incoming ring now works correctly/periodically (user-confirmed). The dial tone is
conclusively not controllable: the modem's full `AT$QCCLAC` list has no tone/ring/
country/region command; `AT+GCI`, `AT+CRSL`, `AT+CALM` all return `ERROR`; `AT+ZVOICETYPE`
is only VoLTE/VoIP. With DIAG locked and secure boot in force, the dial tone (generated in
the modem from its NV region config) is out of reach. The driver persists the allow-listed
AT settings above via UCI + a procd daemon that re-applies on boot and reconnect (WP4,
verified on the device).
