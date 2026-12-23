/*
 * Results files inside a unit test, written to a directory of its own.
 */

static char results_dir[32];

static void
results_enter(void)
{
	(void)snprintf(results_dir, sizeof(results_dir), "%s",
	    "tests/results.XXXXXX");
	if (mkdtemp(results_dir) == NULL || chdir(results_dir) == -1) {
		perror(results_dir);
		exit(1);
	}
}

static void
results_leave(void)
{
	(void)rmdir("results");
	if (chdir("../..") == -1 || rmdir(results_dir) == -1)
		perror(results_dir);
}

/* Read the only results file and remove it. Empty text if there is none. */
static const char *
results_text(void)
{
	static char text[65536];
	DIR *d;
	struct dirent *e;
	FILE *f;
	char path[300];
	size_t n = 0;

	if ((d = opendir("results")) != NULL) {
		while ((e = readdir(d)) != NULL) {
			if (strstr(e->d_name, ".json") == NULL)
				continue;
			(void)snprintf(path, sizeof(path), "results/%s",
			    e->d_name);
			if ((f = fopen(path, "r")) != NULL) {
				n = fread(text, 1, sizeof(text) - 1, f);
				fclose(f);
			}
			(void)unlink(path);
		}
		closedir(d);
	}
	text[n] = '\0';
	return text;
}
