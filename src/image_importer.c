/*
 * image_importer.c
 *
 *  Created on: 17 Oct 2026
 *      Author: tyrrells
 */


#include <dirent.h>
#include <limits.h>
#include <stdio.h>

#include "libexif/exif-data.h"

/*
 * stb is used to create the thumbnails. Its functions are made static so that
 * they don't clash with any other copies of stb loaded by the server.
 */
#if defined (__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#include "stb/stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#if defined (__GNUC__)
#pragma GCC diagnostic pop
#endif

#include "image_importer.h"

#include "dfw_util.h"
#include "study.h"
#include "string_utils.h"
#include "study_jobs.h"
#include "row_jobs.h"
#include "mongodb_tool.h"
#include "math_utils.h"
#include "filesystem_utils.h"
#include "memory_allocations.h"
#include "time_util.h"
#include "plot_jobs.h"

#include "indexing.h"


/*
 *
 * Get list of files
 *
 * Parse each filename to get the Study and Plot number
 *
 * Collate all of the study's images together so that we don't
 * repeatedly get the same Study
 *
 * Add images
 *
 *
 */


static bool MatchFilesOnly (const void * const data_p);

static bool MatchDirectoriesOnly (const void * const data_p);

static int SortByName (const void *v0_p, const void *v1_p);

static char **GetImageFilenamesForMatching (const char * const root_path_s);


static bool CopyImageFile (const char *full_image_filename_s, const char *current_study_id_s, const uint32 study_index, const char *image_name_s, char **image_url_ss, char **thumbnail_url_ss, const FieldTrialServiceData * const data_p);


static char *GetAssetUrl (const char * const asset_filename_s, const FieldTrialServiceData * const data_p);

static char *CreateThumbnailForImage (const unsigned char * const image_data_p, const size_t image_size, const char * const image_dir_s, const char * const local_image_filename_s, const FieldTrialServiceData * const data_p);

static bool CreateThumbnail (const unsigned char * const image_data_p, const size_t image_size, const char * const image_filename_s, const char * const thumbnail_filename_s, const int max_width, const int max_height);

static int GetExifOrientation (const unsigned char * const image_data_p, const size_t image_size);

static unsigned char *ReadFileIntoMemory (const char * const filename_s, size_t *size_p);

static bool WriteMemoryToFile (const unsigned char * const data_p, const size_t size, const char * const filename_s);

static unsigned char *ShrinkImage (const unsigned char * const src_p, const int src_width, const int src_height, const int num_channels, const int dest_width, const int dest_height);

static unsigned char *OrientImage (const unsigned char * const src_p, const int src_width, const int src_height, const int num_channels, const int orientation);

static bool HasFileExtension (const char * const filename_s, const char * const extension_s);


static bool GetStudyIndex (const char * const plot_s, uint32 *index_p);


static bool GetImageName (const char * const full_image_filename_s, char **name_ss);

static bool EnsureSubdirectoryExists (const char * const parent_dir_s, const char * const subdir_s, char **full_subdir_ss);


static bool GetImageIndex (const char *value_s, int *index_p);


static bool CreatePlotImageDirectory (const char * const plot_dir_s, const char * const subdirectory_s);

static bool CreateRootPlotDirectories (const char * const plot_dir_s);


/*
 * The Plots for the current Study that have had images added to them. Each Plot is
 * loaded once, gets all of its images added and is then saved once when we move on
 * to the next Study.
 */
typedef struct PlotCacheNode
{
	ListItem pcn_node;

	Plot *pcn_plot_p;

	/* The number of images added to this Plot that haven't been saved yet */
	uint32 pcn_num_new_images;
} PlotCacheNode;


static PlotCacheNode *AllocatePlotCacheNode (Plot *plot_p);

static void FreePlotCacheNode (ListItem *node_p);

static PlotCacheNode *GetCachedPlotForStudyIndex (LinkedList *cached_plots_p, const uint32 study_index, Study *study_p, MongoTool *mongo_p, const FieldTrialServiceData * const data_p);

static uint32 SaveAndClearCachedPlots (LinkedList *cached_plots_p, MongoTool *mongo_p, const FieldTrialServiceData * const data_p);

static bool AddImageToPlot (Plot *plot_p, struct tm *image_date_p, const uint32 image_index, const Wavelength wavelength, const char *image_name_s, const char *image_url_s, const char *thumbnail_url_s);




static const char * const S_METADATA_DIR_S = "metadata";

static const char * const S_THUMBNAILS_DIR_S = "thumbnails";




OperationStatus OrderImagesByDate (const char * const study_id_s, ServiceJob *job_p, const FieldTrialServiceData * const data_p)
{
	OperationStatus status = OS_FAILED;
	const ViewFormat vf = VF_STORAGE;
	Study *study_p = GetStudyByIdString (study_id_s, vf, data_p);

	if (study_p)
		{
			if (GetStudyPlots (study_p, vf, data_p))
				{
					if (study_p -> st_plots_p -> ll_size > 0)
						{
							MongoTool *mongo_p = GetConfiguredMongoTool (data_p, NULL);

							if (mongo_p)
								{
									PlotNode *plot_node_p = (PlotNode *) (study_p -> st_plots_p -> ll_head_p);
									uint32 num_successes = 0;

									while (plot_node_p)
										{
											Plot *plot_p = plot_node_p -> pn_plot_p;

											if (SortImageSets (plot_p, NULL))
												{
													if (SavePlot (plot_p, mongo_p, data_p))
														{
															++ num_successes;
														}
													else
														{
															PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "SavePlot () for plot [" UINT32_FMT ", " UINT32_FMT "] in \"%s\" failed",
																					 plot_p -> pl_row_index, plot_p -> pl_column_index, plot_p -> pl_parent_p -> st_name_s);

														}

												}
											else
												{
													PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "SortImageSets () for the image sets of plot [" UINT32_FMT ", " UINT32_FMT "] in \"%s\" failed",
																			 plot_p -> pl_row_index, plot_p -> pl_column_index, plot_p -> pl_parent_p -> st_name_s);
												}

											plot_node_p = (PlotNode *) (plot_node_p -> pn_node.ln_next_p);
										}		/* while (plot_node_p) */

									if (num_successes == study_p -> st_plots_p -> ll_size)
										{
											status = OS_SUCCEEDED;
										}
									else if (num_successes > 0)
										{
											status = OS_PARTIALLY_SUCCEEDED;
										}

									FreeMongoTool (mongo_p);
								}		/* if (mongo_p) */
							else
								{

								}

						}		/* if (study_p -> st_plots_p -> ll_size > 0) */
					else
						{
							status = OS_IDLE;
						}

				}		/* if (GetStudyPlots (study_p, vf, data_p)) */
			else
				{
					AddGeneralErrorMessageToServiceJob (job_p, "Failed to get study plots");
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to get plots for study with id \"%s\"", study_id_s);
				}

			FreeStudy (study_p);
		}		/* if (study_p) */
	else
		{
			AddGeneralErrorMessageToServiceJob (job_p, "Failed to find study");
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to get study with id \"%s\"", study_id_s);
		}

	return status;
}



OperationStatus RunImportImages (const char * const import_path_s, ServiceJob *job_p, const FieldTrialServiceData * const data_p)
{
	OperationStatus status = OS_FAILED_TO_START;
	LinkedList *files_p = NULL;
	char **patterns_ss = NULL;

	patterns_ss = GetImageFilenamesForMatching (import_path_s);

	if (patterns_ss)
		{
			char **pattern_ss = patterns_ss;

			files_p = GetMatchingFiles ((const char **) patterns_ss, true, false, MatchFilesOnly);

			if (files_p)
				{
					/*
					 * Sort the list of files by name
					 */
					if (LinkedListSort (files_p, SortByName))
						{
							MongoTool *mongo_p = GetConfiguredMongoTool (data_p, NULL);

							if (mongo_p)
								{
									LinkedList *cached_plots_p = AllocateLinkedList (FreePlotCacheNode);

									if (cached_plots_p)
										{
											LinkedList *study_ids_p = AllocateStringLinkedList ();

											if (study_ids_p)
												{

													/*
													 * Now we need to split the filename into its
													 * separate parts. The format of the names is
													 *
													 * <study code>_<date as ddmmyy>_Fl<flight number>_<wavelength captured e.g. RGB>_Plot<plot number>.<filename extension>
													 */
													const char *delimiter_s = "_";
													StringListNode *node_p = (StringListNode *) (files_p -> ll_head_p);
													char *current_code_s = NULL;
													Study *current_study_p = NULL;
													char current_study_id_s [MONGO_OID_STRING_BUFFER_SIZE] = {};
													uint32 num_successes = 0;
													OperationStatus clear_cached_studies_status = OS_IDLE;

													enum parts
													{
														PA_CODE,
														PA_DATE,
														PA_FLIGHT_NUMBER,
														PA_WAVELENGTH,
														PA_PLOT,
														PA_OPTIONAL_ROTATED,
														PA_NUM_PARTS
													};

													while (node_p)
														{
															const char * const full_image_filename_s = node_p -> sln_string_s;
															const char *local_image_filename_s = GetReadOnlyFilenameOnly (full_image_filename_s);
															LinkedList *parts_p = NULL;

															if (!local_image_filename_s)
																{
																	local_image_filename_s = full_image_filename_s;
																}

															parts_p = ParseStringToStringLinkedList (local_image_filename_s, delimiter_s, false);

															if (parts_p)
																{
																	/* We need at least the code, date, flight, wavelength and plot parts */
																	if (parts_p -> ll_size > PA_PLOT)
																		{
																			StringListNode *parts_node_p = (StringListNode *) (parts_p -> ll_head_p);
																			const char *code_s = parts_node_p -> sln_string_s;

																			if (code_s)
																				{
																					/*
																					 * The first node contains the code, so let's check if it's changed
																					 */
																					if ((current_code_s == NULL) || (strcmp (code_s, current_code_s) != 0))
																						{

																							if (current_study_p)
																								{
																									/* Save all of the previous Study's Plots before we free it */
																									num_successes += SaveAndClearCachedPlots (cached_plots_p, mongo_p, data_p);

																									FreeStudy (current_study_p);
																									current_study_p = NULL;

																								}

																							/*
																							 * Remember the code even if the Study can't be found so that
																							 * we don't repeat the failing lookup for each of its images.
																							 * It must be a copy as code_s is freed along with parts_p.
																							 */
																							if (current_code_s)
																								{
																									FreeCopiedString (current_code_s);
																								}

																							current_code_s = EasyCopyToNewString (code_s);

																							if (!current_code_s)
																								{
																									PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "Failed to copy study code \"%s\"", code_s);
																								}

																							current_study_p = GetStudyByCode (code_s, data_p);

																							if (current_study_p)
																								{
																									PopulateBSONOidIntoString (current_study_p -> st_id_p, current_study_id_s);

																									if (!AddStringToStringLinkedList (study_ids_p, current_study_id_s, MF_DEEP_COPY))
																										{
																											PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "Failed to add study id \"%s\" to studies list", current_study_id_s);
																										}

																								}
																							else
																								{
																									char *error_s = ConcatenateVarargsStrings ("Failed to find study with code ", code_s, NULL);

																									if (error_s)
																										{
																											AddGeneralErrorMessageToServiceJob (job_p, error_s);
																											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, error_s);
																											FreeCopiedString (error_s);
																										}
																									else
																										{
																											AddGeneralErrorMessageToServiceJob (job_p, "Failed to find study for given code");
																											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to find study with code \"%s\"", code_s);
																										}
																								}

																						}		/* if (strcmp (parts_node_p -> sln_string_s, current_code_s) != 0) */

																					/* Now find the matching plot and add the image to its list */
																					if (current_study_p)
																						{
																							/* Let's get the plot */
																							uint32 study_index = 0;
																							struct tm image_date = { 0 };

																							/* date */
																							parts_node_p = (StringListNode *) (parts_node_p -> sln_node.ln_next_p);

																							if (SetTimeFromDDMMYYString (&image_date, parts_node_p -> sln_string_s))
																								{
																									parts_node_p = (StringListNode *) (parts_node_p -> sln_node.ln_next_p);
																									int temp = -1;

																									/* flight */
																									if (GetImageIndex (parts_node_p -> sln_string_s, &temp))
																										{
																											if (temp >= 0)
																												{
																													uint32 image_index = (uint32) temp;
																													Wavelength wavelength;

																													/* Get the wavelength */
																													parts_node_p = (StringListNode *) (parts_node_p -> sln_node.ln_next_p);
																													if (GetWavelengthFromString (parts_node_p -> sln_string_s, &wavelength))
																														{

																															/* plot index */
																															parts_node_p = (StringListNode *) (parts_node_p -> sln_node.ln_next_p);
																															if (GetStudyIndex (parts_node_p -> sln_string_s, &study_index))
																																{
																																	char *image_url_s = NULL;
																																	char *thumbnail_url_s = NULL;
																																	char *default_image_name_s = "original";
																																	char *image_name_s = default_image_name_s;

																																	/* optional suffix */
																																	parts_node_p = (StringListNode *) (parts_node_p -> sln_node.ln_next_p);

																																	if (parts_node_p)
																																		{
																																			if (!GetImageName (parts_node_p -> sln_string_s, &image_name_s))
																																				{
																																					/* error getting name */
																																				}
																																		}


																																	if (CopyImageFile (full_image_filename_s, current_study_id_s, study_index, image_name_s, &image_url_s, &thumbnail_url_s, data_p))
																																		{
																																			PlotCacheNode *cache_node_p = GetCachedPlotForStudyIndex (cached_plots_p, study_index, current_study_p, mongo_p, data_p);

																																			if (cache_node_p)
																																				{
																																					/* The Plot is saved later by SaveAndClearCachedPlots () */
																																					if (AddImageToPlot (cache_node_p -> pcn_plot_p, &image_date, image_index, wavelength, image_name_s, image_url_s, thumbnail_url_s))
																																						{
																																							++ (cache_node_p -> pcn_num_new_images);
																																						}
																																					else
																																						{
																																							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AddImageToPlot () failed for \"%s\"", full_image_filename_s);
																																						}
																																				}
																																			else
																																				{
																																					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to get plot for study index " UINT32_FMT " from study \"%s\"", study_index, current_study_p -> st_name_s);
																																				}


																																			FreeCopiedString (image_url_s);

																																			if (thumbnail_url_s)
																																				{
																																					FreeCopiedString (thumbnail_url_s);
																																				}

																																		}		/* if (CopyImageFile (full_image_filename_s, current_study_id_s, &image_url_s, &thumbnail_url_s, data_p)) */
																																	else
																																		{
																																			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "CopyImageFile () failed for \"%s\"", full_image_filename_s);
																																		}

																																	if ((image_name_s != NULL) && (image_name_s != default_image_name_s))
																																		{
																																			FreeCopiedString (image_name_s);
																																		}

																																}		/* if (GetStudyIndex (plot_s, &study_index)) */
																															else
																																{
																																	PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to get study_index from \"%s\"", parts_node_p -> sln_string_s);
																																}


																														}		/* if (GetWavelengthFromString (parts_node_p -> sln_string_s, &wavelength)) */
																													else
																														{
																															PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "GetWavelengthFromString () found illegal wavelength \"%s\" from \"%s\"", parts_node_p -> sln_string_s, local_image_filename_s);

																														}

																												}		/* if (temp >= 0) */
																											else
																												{
																													PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "GetImageIndex () found illegal index %d from \"%s\"", temp, local_image_filename_s);
																												}


																										}		/* if (GetImageIndex (parts_node_p -> sln_string_s, &temp)) */
																									else
																										{
																											PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "GetImageIndex () failed for \"%s\" from \"%s\"", parts_node_p -> sln_string_s, local_image_filename_s);
																										}


																								}		/* if (SetTimeFromDDMMYYString (&image_date, date_s)) */
																							else
																								{
																									PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "SetTimeFromDDMMYYString () failed for \"%s\" from \"%s\"", parts_node_p -> sln_string_s, local_image_filename_s);
																								}

																						}		/* if (current_study_p) */


																				}		/* if (code_s) */
																			else
																				{
																					PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "No code found for \"%s\"", local_image_filename_s);
																				}

																		}		/* if (parts_p -> ll_size > PA_PLOT) */
																	else
																		{
																			PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "parts_p found " UINT32_FMT " parts for \"%s\"", parts_p -> ll_size, local_image_filename_s);
																		}

																	FreeLinkedList (parts_p);
																}		/* if (parts_p) */
															else
																{
																	PrintErrors (STM_LEVEL_WARNING, __FILE__, __LINE__, "ParseStringToStringLinkedList () failed for \"%s\"", local_image_filename_s);
																}

															node_p = (StringListNode *) (node_p -> sln_node.ln_next_p);
														}		/* while (node_p) */


													if (current_study_p)
														{
															/* Save the final Study's Plots */
															num_successes += SaveAndClearCachedPlots (cached_plots_p, mongo_p, data_p);

															FreeStudy (current_study_p);
														}

													if (current_code_s)
														{
															FreeCopiedString (current_code_s);
														}

													if (num_successes == files_p -> ll_size)
														{
															status = OS_SUCCEEDED;
														}
													else if (num_successes > 0)
														{
															status = OS_PARTIALLY_SUCCEEDED;
														}


													/*
													 * These Studies have been updated so clear any cached versions
													 */
													if ((num_successes > 0) && (study_ids_p -> ll_size > 0))
														{
															clear_cached_studies_status = RemoveCachedStudies (study_ids_p, data_p);

															MergeOperationStatuses (&status, clear_cached_studies_status);
														}

													FreeLinkedList (study_ids_p);
												}		/* if (study_ids_p) */
											else
												{

												}

											FreeLinkedList (cached_plots_p);

										}		/* if (cached_plots_p) */
									else
										{
											AddGeneralErrorMessageToServiceJob (job_p, "Failed to allocate memory to import images");
											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AllocateLinkedList () failed for importing images from \"%s\"", import_path_s);
										}

									FreeMongoTool (mongo_p);
								}		/* if (mongo_p) */
							else
								{
									AddGeneralErrorMessageToServiceJob (job_p, "Failed to get tool to connect to database");
									PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AllocateMongoTool () failed for importing images from \"%s\"", import_path_s);
								}


						}		/* if (LinkedListSort (files_p, SortByName)) */

					FreeLinkedList (files_p);
				}		/* if (files_p) */



			while (*pattern_ss)
				{
					FreeCopiedString (*pattern_ss);
					++ pattern_ss;
				}

			FreeMemory (patterns_ss);
		}		/* if (patterns_ss) */


	return status;
}




/**
 * Add an image to a Plot, creating the ImageSet for its date, flight and wavelength
 * if the Plot doesn't already have one.
 *
 * A new ImageSet is only added to the Plot once the image has been added to it so
 * that a failure doesn't leave an empty ImageSet on the Plot.
 *
 * @return <code>true</code> if the image was added successfully, <code>false</code> otherwise.
 */
static bool AddImageToPlot (Plot *plot_p, struct tm *image_date_p, const uint32 image_index, const Wavelength wavelength, const char *image_name_s, const char *image_url_s, const char *thumbnail_url_s)
{
	bool success_flag = false;
	ImageObject *io_p = AllocateImageObject (image_name_s, image_url_s, thumbnail_url_s);

	if (io_p)
		{
			/* Is it an existing ImageSet? */
			ImageSet *image_set_p = GetPlotImageSet (plot_p, image_date_p, image_index, wavelength);

			if (image_set_p)
				{
					if (AddImageObjectToImageSet (image_set_p, io_p) == OS_SUCCEEDED)
						{
							success_flag = true;
						}
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AddImageObjectToImageSet () failed for \"%s\"", image_url_s);
							FreeImageObject (io_p);
						}
				}
			else
				{
					image_set_p = AllocateImageSet (image_date_p, image_index, wavelength);

					if (image_set_p)
						{
							if (AddImageObjectToImageSet (image_set_p, io_p) == OS_SUCCEEDED)
								{
									if (AddImageSetToPlot (plot_p, image_set_p))
										{
											success_flag = true;
										}
									else
										{
											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AddImageSetToPlot () failed for \"%s\", \"%s\"", image_url_s,
																	 thumbnail_url_s ? thumbnail_url_s : "");

											/* This also frees io_p */
											FreeImageSet (image_set_p);
										}
								}
							else
								{
									PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AddImageObjectToImageSet () failed for \"%s\"", image_url_s);
									FreeImageObject (io_p);
									FreeImageSet (image_set_p);
								}
						}
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AllocateImageSet () failed for \"%s\"", image_url_s);
							FreeImageObject (io_p);
						}
				}
		}
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AllocateImageObject () failed for \"%s\", \"%s\"", image_url_s,
									 thumbnail_url_s ? thumbnail_url_s : "");
		}

	return success_flag;
}


static PlotCacheNode *AllocatePlotCacheNode (Plot *plot_p)
{
	PlotCacheNode *node_p = (PlotCacheNode *) AllocMemory (sizeof (PlotCacheNode));

	if (node_p)
		{
			InitListItem (& (node_p -> pcn_node));
			node_p -> pcn_plot_p = plot_p;
			node_p -> pcn_num_new_images = 0;
		}

	return node_p;
}


static void FreePlotCacheNode (ListItem *node_p)
{
	PlotCacheNode *cache_node_p = (PlotCacheNode *) node_p;

	if (cache_node_p -> pcn_plot_p)
		{
			FreePlot (cache_node_p -> pcn_plot_p);
		}

	FreeMemory (cache_node_p);
}


/**
 * Get the cached Plot containing the Row with the given study index, loading it from
 * the database and adding it to the cache if it isn't already there.
 *
 * A Plot can contain more than one Row so a newly-loaded Plot is checked against the
 * cached ones by its id. This stops us from having two copies of the same Plot where
 * saving one would overwrite the images added to the other.
 *
 * @return The cache node for the Plot or <code>NULL</code> upon error.
 */
static PlotCacheNode *GetCachedPlotForStudyIndex (LinkedList *cached_plots_p, const uint32 study_index, Study *study_p, MongoTool *mongo_p, const FieldTrialServiceData * const data_p)
{
	PlotCacheNode *node_p = (PlotCacheNode *) (cached_plots_p -> ll_head_p);
	Row *row_p = NULL;

	/* Do we already have it? */
	while (node_p)
		{
			if (GetRowFromPlotByStudyIndex (node_p -> pcn_plot_p, study_index))
				{
					return node_p;
				}

			node_p = (PlotCacheNode *) (node_p -> pcn_node.ln_next_p);
		}

	row_p = GetRowByStudyIndex (study_index, study_p, VF_STORAGE, mongo_p, data_p);

	if (row_p)
		{
			Plot *plot_p = row_p -> ro_plot_p;

			/* Is it a Plot that we've already loaded for another of its Rows? */
			node_p = (PlotCacheNode *) (cached_plots_p -> ll_head_p);

			while (node_p)
				{
					if (bson_oid_equal (node_p -> pcn_plot_p -> pl_id_p, plot_p -> pl_id_p))
						{
							FreePlot (plot_p);
							return node_p;
						}

					node_p = (PlotCacheNode *) (node_p -> pcn_node.ln_next_p);
				}

			node_p = AllocatePlotCacheNode (plot_p);

			if (node_p)
				{
					LinkedListAddTail (cached_plots_p, & (node_p -> pcn_node));
				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "AllocatePlotCacheNode () failed for study index " UINT32_FMT, study_index);
					FreePlot (plot_p);
				}
		}
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "GetRowByStudyIndex () failed for study index " UINT32_FMT " from study \"%s\"", study_index, study_p -> st_name_s);
		}

	return node_p;
}


/**
 * Save each cached Plot that has had images added to it and then empty the cache.
 *
 * @return The number of images that were saved.
 */
static uint32 SaveAndClearCachedPlots (LinkedList *cached_plots_p, MongoTool *mongo_p, const FieldTrialServiceData * const data_p)
{
	uint32 num_saved_images = 0;
	PlotCacheNode *node_p = (PlotCacheNode *) (cached_plots_p -> ll_head_p);

	while (node_p)
		{
			if (node_p -> pcn_num_new_images > 0)
				{
					if (SavePlot (node_p -> pcn_plot_p, mongo_p, data_p))
						{
							num_saved_images += node_p -> pcn_num_new_images;
						}
					else
						{
							char plot_id_s [MONGO_OID_STRING_BUFFER_SIZE];

							PopulateBSONOidIntoString (node_p -> pcn_plot_p -> pl_id_p, plot_id_s);
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "SavePlot () failed for plot \"%s\" losing " UINT32_FMT " images", plot_id_s, node_p -> pcn_num_new_images);
						}
				}

			node_p = (PlotCacheNode *) (node_p -> pcn_node.ln_next_p);
		}

	ClearLinkedList (cached_plots_p);

	return num_saved_images;
}


void ImportImages (const char * const code_s, const ViewFormat format, const FieldTrialServiceData * const data_p)
{
	Study *study_p = GetDFWObjectByNamedStringField (ST_CODE_S, code_s, DFTD_STUDY, GetStudyCallback, format, data_p);

}



OperationStatus ImportImage (Study *study_p, const ViewFormat format, const FieldTrialServiceData * const data_p)
{
	OperationStatus status = OS_FAILED;


	return status;
}



/**
 * Copy the image file into the appropriate directory, create its thumbnail and calculate the urls
 * for both of them.
 *
 * @param full_image_filename_s The path to the image file that will be used.
 * @param current_study_id_s The Id for the current sStudy as a string.
 * @param study_index The study index of this plot within its Study.
 * @param image_url_ss A pointer to the string where the resultant image url will be set upon success.
 * @param thumbnail_url_ss A pointer to the string where the resultant thumbnail url will be set. If the
 * thumbnail could not be created, this will be set to <code>NULL</code>.
 * @param data_p The configured FieldTrialServiceData.
 * @return <code>true</code> if the file was copied successfully and the image url set, <code>false</code> otherwise.
 */
static bool CopyImageFile (const char *full_image_filename_s, const char *current_study_id_s, const uint32 study_index, const char *image_name_s, char **image_url_ss, char **thumbnail_url_ss, const FieldTrialServiceData * const data_p)
{
	bool success_flag = false;


	char *study_index_s = ConvertUnsignedIntegerToString (study_index);

	*thumbnail_url_ss = NULL;

	if (study_index_s)
		{
			char sep_s [2];
			const char c = GetFileSeparatorChar ();
			const size_t l = strlen (data_p -> dftsd_assets_path_s);
			char *study_assets_path_s;
			const char *assets_path_sep_s = "";

			*sep_s = c;
			* (sep_s + 1) = '\0';


			if ((* ((data_p -> dftsd_assets_path_s) + l - 1)) == c)
				{
					assets_path_sep_s = "";
				}
			else
				{
					assets_path_sep_s = sep_s;
				}

			study_assets_path_s = ConcatenateVarargsStrings (data_p -> dftsd_assets_path_s, assets_path_sep_s, current_study_id_s, sep_s, "plot_", study_index_s, NULL);

			if (study_assets_path_s)
				{
					if (CreateRootPlotDirectories (study_assets_path_s))
						{
							char *dest_dir_s = MakeFilename (study_assets_path_s, image_name_s);

							if (dest_dir_s)
								{
									if (CreatePlotImageDirectory (study_assets_path_s, image_name_s))
										{
											char *local_image_filename_s = GetFilenameOnly (full_image_filename_s);

											if (local_image_filename_s)
												{
													char *dest_filename_s = MakeFilename (dest_dir_s, local_image_filename_s);

													if (dest_filename_s)
														{
															/*
															 * Read the image once and use the same buffer to both copy it
															 * and make its thumbnail rather than reading the file again.
															 */
															size_t image_size = 0;
															unsigned char *image_data_p = ReadFileIntoMemory (full_image_filename_s, &image_size);

															if (image_data_p)
																{
																	if (WriteMemoryToFile (image_data_p, image_size, dest_filename_s))
																		{
																			char *image_url_s = GetAssetUrl (dest_filename_s, data_p);

																			if (image_url_s)
																				{
																					*image_url_ss = image_url_s;
																					success_flag = true;

																					/*
																					 * A missing thumbnail isn't fatal as the image itself is still
																					 * available.
																					 */
																					*thumbnail_url_ss = CreateThumbnailForImage (image_data_p, image_size, dest_dir_s, local_image_filename_s, data_p);
																				}		/* if (image_url_s) */

																		}		/* if (WriteMemoryToFile (image_data_p, image_size, dest_filename_s)) */
																	else
																		{
																			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "WriteMemoryToFile () failed for \"%s\" to \"%s\"", full_image_filename_s, dest_filename_s);
																		}

																	FreeMemory (image_data_p);
																}		/* if (image_data_p) */
															else
																{
																	PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "ReadFileIntoMemory () failed for \"%s\"", full_image_filename_s);
																}

															FreeCopiedString (dest_filename_s);
														}		/* if (dest_filename_s) */
													else
														{
															PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", dest_dir_s, local_image_filename_s);
														}

													FreeCopiedString (local_image_filename_s);
												}		/* if (local_image_filename_s) */
											else
												{
													PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "GetFilenameOnly () failed for \"%s\"", full_image_filename_s);
												}
										}		/* if (EnsureDirectoryExists (dest_dir_s)) */
									else
										{
											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureDirectoryExists () failed for \"%s\"", dest_dir_s);
										}



									if (dest_dir_s != study_assets_path_s)
										{
											FreeCopiedString (dest_dir_s);
										}

								}		/* if (dest_dir_s) */
							else
								{
									PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", study_assets_path_s, image_name_s);
								}

						}		/* if (CreatePlotImageDirectories (study_assets_path_s)) */
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "CreatePlotImageDirectories () failed for \"%s\"", study_assets_path_s);
						}

					FreeCopiedString (study_assets_path_s);
				}		/* if (study_assets_path_s) */
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", data_p -> dftsd_assets_path_s, current_study_id_s);
				}

			FreeCopiedString (study_index_s);
		}		/* if (study_index_s) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "ConvertUnsignedIntegerToString () failed for " UINT32_FMT, study_index);
		}

	return success_flag;
}


/**
 * Get the url for a file that is stored within the configured assets directory.
 *
 * @param asset_filename_s The full path to the file. This must be within the assets directory.
 * @param data_p The configured FieldTrialServiceData.
 * @return The url which the caller must free with FreeCopiedString () or <code>NULL</code> upon error.
 */
static char *GetAssetUrl (const char * const asset_filename_s, const FieldTrialServiceData * const data_p)
{
	const char *filename_from_root_s = asset_filename_s + strlen (data_p -> dftsd_assets_path_s);
	const char sep = GetFileSeparatorChar ();
	char *url_s = NULL;

	/* scroll past any separators */
	while ((*filename_from_root_s != '\0') && (*filename_from_root_s == sep))
		{
			++ filename_from_root_s;
		}

	url_s = MakeFilename (data_p -> dftsd_fd_url_s, filename_from_root_s);

	if (!url_s)
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", data_p -> dftsd_fd_url_s, filename_from_root_s);
		}

	return url_s;
}


/**
 * Create a thumbnail for an image that has been copied into a plot's directory.
 *
 * @param image_data_p The contents of the image file.
 * @param image_size The size in bytes of image_data_p.
 * @param image_dir_s The directory containing the copied image. The thumbnail will be
 * stored in its thumbnails subdirectory.
 * @param local_image_filename_s The filename, without any path, of the image. The thumbnail
 * will use the same filename.
 * @param data_p The configured FieldTrialServiceData.
 * @return The url of the thumbnail which the caller must free with FreeCopiedString ()
 * or <code>NULL</code> upon error.
 */
static char *CreateThumbnailForImage (const unsigned char * const image_data_p, const size_t image_size, const char * const image_dir_s, const char * const local_image_filename_s, const FieldTrialServiceData * const data_p)
{
	char *thumbnail_url_s = NULL;
	char *thumbnails_dir_s = MakeFilename (image_dir_s, S_THUMBNAILS_DIR_S);

	if (thumbnails_dir_s)
		{
			/*
			 * stb can only write jpeg and png files so any other formats,
			 * e.g. gif, will have png thumbnails.
			 */
			char *thumbnail_local_filename_s = NULL;

			if (HasFileExtension (local_image_filename_s, "jpg") || HasFileExtension (local_image_filename_s, "jpeg") || HasFileExtension (local_image_filename_s, "png"))
				{
					thumbnail_local_filename_s = EasyCopyToNewString (local_image_filename_s);
				}
			else
				{
					thumbnail_local_filename_s = ConcatenateStrings (local_image_filename_s, ".png");
				}

			if (thumbnail_local_filename_s)
				{
					char *thumbnail_filename_s = MakeFilename (thumbnails_dir_s, thumbnail_local_filename_s);

					if (thumbnail_filename_s)
						{
							if (CreateThumbnail (image_data_p, image_size, local_image_filename_s, thumbnail_filename_s, data_p -> dftsd_max_thumbnail_width , data_p -> dftsd_max_thumbnail_height))
								{
									thumbnail_url_s = GetAssetUrl (thumbnail_filename_s, data_p);
								}

							FreeCopiedString (thumbnail_filename_s);
						}		/* if (thumbnail_filename_s) */
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", thumbnails_dir_s, thumbnail_local_filename_s);
						}

					FreeCopiedString (thumbnail_local_filename_s);
				}		/* if (thumbnail_local_filename_s) */
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to create thumbnail filename for \"%s\"", local_image_filename_s);
				}

			FreeCopiedString (thumbnails_dir_s);
		}		/* if (thumbnails_dir_s) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", image_dir_s, S_THUMBNAILS_DIR_S);
		}

	return thumbnail_url_s;
}


/**
 * Create a thumbnail of an image which will fit within the given dimensions whilst
 * keeping the original aspect ratio. Any EXIF orientation will be applied so that the
 * thumbnail is the right way up.
 *
 * @param image_data_p The contents of the image file to create the thumbnail for.
 * @param image_size The size in bytes of image_data_p.
 * @param image_filename_s The name of the image, used only for error messages.
 * @param thumbnail_filename_s The filename to save the thumbnail to. If it has a jpg or jpeg
 * extension, it will be saved as a jpeg, otherwise it will be saved as a png.
 * @param max_width The maximum width of the thumbnail.
 * @param max_height The maximum height of the thumbnail.
 * @return <code>true</code> if the thumbnail was created successfully, <code>false</code> otherwise.
 */
static bool CreateThumbnail (const unsigned char * const image_data_p, const size_t image_size, const char * const image_filename_s, const char * const thumbnail_filename_s, const int max_width, const int max_height)
{
	bool success_flag = false;
	int width;
	int height;
	int num_file_channels;

	/* stb takes the buffer length as an int */
	if (image_size > INT_MAX)
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "\"%s\" is too large to make a thumbnail from at " SIZET_FMT " bytes", image_filename_s, image_size);
		}
	else if (stbi_info_from_memory (image_data_p, (int) image_size, &width, &height, &num_file_channels))
		{
			/* Keep any alpha channel and convert greyscale to RGB */
			const int num_channels = ((num_file_channels == 2) || (num_file_channels == 4)) ? 4 : 3;
			unsigned char *image_p = stbi_load_from_memory (image_data_p, (int) image_size, &width, &height, &num_file_channels, num_channels);

			if (image_p)
				{
					const int orientation = GetExifOrientation (image_data_p, image_size);

					/* Orientations 5 - 8 swap the width and height */
					const bool swap_flag = (orientation >= 5);
					const double oriented_width = swap_flag ? height : width;
					const double oriented_height = swap_flag ? width : height;
					double scale = 1.0;
					int thumbnail_width;
					int thumbnail_height;
					unsigned char *shrunk_image_p = NULL;

					if (oriented_width > max_width)
						{
							scale = max_width / oriented_width;
						}

					if (oriented_height * scale > max_height)
						{
							scale = max_height / oriented_height;
						}

					thumbnail_width = (int) (width * scale + 0.5);
					thumbnail_height = (int) (height * scale + 0.5);

					if (thumbnail_width < 1)
						{
							thumbnail_width = 1;
						}

					if (thumbnail_height < 1)
						{
							thumbnail_height = 1;
						}

					shrunk_image_p = ShrinkImage (image_p, width, height, num_channels, thumbnail_width, thumbnail_height);

					if (shrunk_image_p)
						{
							unsigned char *thumbnail_p = OrientImage (shrunk_image_p, thumbnail_width, thumbnail_height, num_channels, orientation);

							if (thumbnail_p)
								{
									int res;

									if (swap_flag)
										{
											const int temp = thumbnail_width;
											thumbnail_width = thumbnail_height;
											thumbnail_height = temp;
										}

									if (HasFileExtension (thumbnail_filename_s, "jpg") || HasFileExtension (thumbnail_filename_s, "jpeg"))
										{
											res = stbi_write_jpg (thumbnail_filename_s, thumbnail_width, thumbnail_height, num_channels, thumbnail_p, 90);
										}
									else
										{
											res = stbi_write_png (thumbnail_filename_s, thumbnail_width, thumbnail_height, num_channels, thumbnail_p, thumbnail_width * num_channels);
										}

									if (res != 0)
										{
											success_flag = true;
										}
									else
										{
											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to write thumbnail \"%s\"", thumbnail_filename_s);
										}

									if (thumbnail_p != shrunk_image_p)
										{
											FreeMemory (thumbnail_p);
										}
								}		/* if (thumbnail_p) */
							else
								{
									PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to orient thumbnail for \"%s\"", image_filename_s);
								}

							FreeMemory (shrunk_image_p);
						}		/* if (shrunk_image_p) */
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to shrink \"%s\" to " INT32_FMT " x " INT32_FMT, image_filename_s, thumbnail_width, thumbnail_height);
						}

					stbi_image_free (image_p);
				}		/* if (image_p) */
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "stbi_load_from_memory () failed for \"%s\": %s", image_filename_s, stbi_failure_reason ());
				}

		}		/* if (stbi_info_from_memory (image_data_p, (int) image_size, &width, &height, &num_file_channels)) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "stbi_info_from_memory () failed for \"%s\": %s", image_filename_s, stbi_failure_reason ());
		}

	return success_flag;
}


/**
 * Get the EXIF orientation of an image.
 *
 * @param image_data_p The contents of the image file to check.
 * @param image_size The size in bytes of image_data_p.
 * @return The orientation from 1 to 8 as defined by the EXIF specification. If the image
 * has no valid orientation, 1 will be returned meaning that no transformation is needed.
 */
static int GetExifOrientation (const unsigned char * const image_data_p, const size_t image_size)
{
	int orientation = 1;
	ExifData *exif_p = NULL;

	/* libexif takes the buffer length as an unsigned int */
	if (image_size <= UINT_MAX)
		{
			exif_p = exif_data_new_from_data (image_data_p, (unsigned int) image_size);
		}

	if (exif_p)
		{
			ExifEntry *entry_p = exif_data_get_entry (exif_p, EXIF_TAG_ORIENTATION);

			if ((entry_p) && (entry_p -> format == EXIF_FORMAT_SHORT))
				{
					const int value = exif_get_short (entry_p -> data, exif_data_get_byte_order (exif_p));

					if ((value >= 1) && (value <= 8))
						{
							orientation = value;
						}
				}

			exif_data_unref (exif_p);
		}

	return orientation;
}


/**
 * Shrink an image by averaging each block of source pixels that maps onto
 * a destination pixel.
 *
 * @param src_p The source pixels.
 * @param src_width The width of the source image.
 * @param src_height The height of the source image.
 * @param num_channels The number of bytes per pixel in both images. This must be from 1 to 4.
 * @param dest_width The width of the shrunk image. This must not be greater than src_width.
 * @param dest_height The height of the shrunk image. This must not be greater than src_height.
 * @return The shrunk image which the caller must free with FreeMemory () or <code>NULL</code> upon error.
 */
static unsigned char *ShrinkImage (const unsigned char * const src_p, const int src_width, const int src_height, const int num_channels, const int dest_width, const int dest_height)
{
	unsigned char *dest_p = (unsigned char *) AllocMemory ((size_t) dest_width * (size_t) dest_height * (size_t) num_channels);

	if (dest_p)
		{
			const size_t src_row_size = (size_t) src_width * (size_t) num_channels;
			unsigned char *dest_pixel_p = dest_p;
			int y;

			for (y = 0; y < dest_height; ++ y)
				{
					const int y0 = (int) (((int64) y * src_height) / dest_height);
					int y1 = (int) (((int64) (y + 1) * src_height) / dest_height);
					int x;

					if (y1 <= y0)
						{
							y1 = y0 + 1;
						}

					for (x = 0; x < dest_width; ++ x)
						{
							const int x0 = (int) (((int64) x * src_width) / dest_width);
							int x1 = (int) (((int64) (x + 1) * src_width) / dest_width);
							uint32 count;
							uint32 half_count;
							size_t block_row_size;
							const unsigned char *src_row_p;
							int i;

							if (x1 <= x0)
								{
									x1 = x0 + 1;
								}

							count = (uint32) ((x1 - x0) * (y1 - y0));
							half_count = count / 2;
							block_row_size = (size_t) (x1 - x0) * (size_t) num_channels;
							src_row_p = src_p + ((size_t) y0 * src_row_size) + ((size_t) x0 * (size_t) num_channels);

							/*
							 * Total all of the channels in a single pass over the block. The common
							 * RGB and RGBA cases have their own loops as these are much faster than
							 * the general one, especially in unoptimised builds.
							 */
							if (num_channels == 3)
								{
									uint32 r = 0, g = 0, b = 0;

									for (i = y0; i < y1; ++ i, src_row_p += src_row_size)
										{
											const unsigned char *src_pixel_p = src_row_p;
											const unsigned char * const end_p = src_row_p + block_row_size;

											while (src_pixel_p < end_p)
												{
													r += src_pixel_p [0];
													g += src_pixel_p [1];
													b += src_pixel_p [2];
													src_pixel_p += 3;
												}
										}

									dest_pixel_p [0] = (unsigned char) ((r + half_count) / count);
									dest_pixel_p [1] = (unsigned char) ((g + half_count) / count);
									dest_pixel_p [2] = (unsigned char) ((b + half_count) / count);
									dest_pixel_p += 3;
								}
							else if (num_channels == 4)
								{
									uint32 r = 0, g = 0, b = 0, a = 0;

									for (i = y0; i < y1; ++ i, src_row_p += src_row_size)
										{
											const unsigned char *src_pixel_p = src_row_p;
											const unsigned char * const end_p = src_row_p + block_row_size;

											while (src_pixel_p < end_p)
												{
													r += src_pixel_p [0];
													g += src_pixel_p [1];
													b += src_pixel_p [2];
													a += src_pixel_p [3];
													src_pixel_p += 4;
												}
										}

									dest_pixel_p [0] = (unsigned char) ((r + half_count) / count);
									dest_pixel_p [1] = (unsigned char) ((g + half_count) / count);
									dest_pixel_p [2] = (unsigned char) ((b + half_count) / count);
									dest_pixel_p [3] = (unsigned char) ((a + half_count) / count);
									dest_pixel_p += 4;
								}
							else
								{
									uint32 totals [4] = { 0, 0, 0, 0 };
									int c;

									for (i = y0; i < y1; ++ i, src_row_p += src_row_size)
										{
											const unsigned char *src_pixel_p = src_row_p;
											const unsigned char * const end_p = src_row_p + block_row_size;

											while (src_pixel_p < end_p)
												{
													for (c = 0; c < num_channels; ++ c)
														{
															totals [c] += src_pixel_p [c];
														}

													src_pixel_p += num_channels;
												}
										}

									for (c = 0; c < num_channels; ++ c)
										{
											*dest_pixel_p = (unsigned char) ((totals [c] + half_count) / count);
											++ dest_pixel_p;
										}
								}
						}
				}
		}

	return dest_p;
}


/**
 * Apply an EXIF orientation to an image so that it is the right way up.
 *
 * @param src_p The source pixels.
 * @param src_width The width of the source image.
 * @param src_height The height of the source image.
 * @param num_channels The number of bytes per pixel.
 * @param orientation The EXIF orientation from 1 to 8. For values of 5 to 8, the
 * width and height of the resultant image are swapped.
 * @return If orientation is 1, src_p is returned. Otherwise it is a new image which the caller
 * must free with FreeMemory () or <code>NULL</code> upon error.
 */
static unsigned char *OrientImage (const unsigned char * const src_p, const int src_width, const int src_height, const int num_channels, const int orientation)
{
	unsigned char *dest_p = NULL;
	const bool swap_flag = (orientation >= 5);
	const int dest_width = swap_flag ? src_height : src_width;
	const int dest_height = swap_flag ? src_width : src_height;

	if (orientation == 1)
		{
			return (unsigned char *) src_p;
		}

	dest_p = (unsigned char *) AllocMemory ((size_t) dest_width * (size_t) dest_height * (size_t) num_channels);

	if (dest_p)
		{
			unsigned char *dest_pixel_p = dest_p;
			int y;

			for (y = 0; y < dest_height; ++ y)
				{
					int x;

					for (x = 0; x < dest_width; ++ x)
						{
							int src_x;
							int src_y;

							switch (orientation)
							{
								case 2:		/* mirrored horizontally */
									src_x = src_width - 1 - x;
									src_y = y;
									break;

								case 3:		/* rotated 180 */
									src_x = src_width - 1 - x;
									src_y = src_height - 1 - y;
									break;

								case 4:		/* mirrored vertically */
									src_x = x;
									src_y = src_height - 1 - y;
									break;

								case 5:		/* transposed */
									src_x = y;
									src_y = x;
									break;

								case 6:		/* needs rotating 90 clockwise */
									src_x = y;
									src_y = src_height - 1 - x;
									break;

								case 7:		/* transversed */
									src_x = src_width - 1 - y;
									src_y = src_height - 1 - x;
									break;

								case 8:		/* needs rotating 90 anticlockwise */
									src_x = src_width - 1 - y;
									src_y = x;
									break;

								default:
									src_x = x;
									src_y = y;
									break;
							}

							memcpy (dest_pixel_p, src_p + (((size_t) src_y * src_width) + src_x) * num_channels, num_channels);
							dest_pixel_p += num_channels;
						}
				}
		}

	return dest_p;
}


/**
 * Read the whole of a file into memory.
 *
 * @param filename_s The file to read.
 * @param size_p Where the size in bytes of the file will be stored upon success.
 * @return The contents of the file which the caller must free with FreeMemory ()
 * or <code>NULL</code> upon error.
 */
static unsigned char *ReadFileIntoMemory (const char * const filename_s, size_t *size_p)
{
	unsigned char *data_p = NULL;
	FILE *in_f = fopen (filename_s, "rb");

	if (in_f)
		{
			if (fseek (in_f, 0, SEEK_END) == 0)
				{
					const long size = ftell (in_f);

					if ((size > 0) && (fseek (in_f, 0, SEEK_SET) == 0))
						{
							data_p = (unsigned char *) AllocMemory ((size_t) size);

							if (data_p)
								{
									if (fread (data_p, 1, (size_t) size, in_f) == (size_t) size)
										{
											*size_p = (size_t) size;
										}
									else
										{
											PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to read %ld bytes from \"%s\"", size, filename_s);
											FreeMemory (data_p);
											data_p = NULL;
										}
								}
							else
								{
									PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to allocate %ld bytes for \"%s\"", size, filename_s);
								}
						}
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to get the size of \"%s\"", filename_s);
						}
				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to seek to the end of \"%s\"", filename_s);
				}

			fclose (in_f);
		}
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to open \"%s\" for reading", filename_s);
		}

	return data_p;
}


/**
 * Write a block of memory to a file, replacing any existing file. If the write fails,
 * the partially-written file is removed.
 *
 * @param data_p The data to write.
 * @param size The size in bytes of data_p.
 * @param filename_s The file to write to.
 * @return <code>true</code> if the data was written successfully, <code>false</code> otherwise.
 */
static bool WriteMemoryToFile (const unsigned char * const data_p, const size_t size, const char * const filename_s)
{
	bool success_flag = false;
	FILE *out_f = fopen (filename_s, "wb");

	if (out_f)
		{
			if (fwrite (data_p, 1, size, out_f) == size)
				{
					success_flag = true;
				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to write " SIZET_FMT " bytes to \"%s\"", size, filename_s);
				}

			/* fclose () flushes the data so this can fail too */
			if (fclose (out_f) != 0)
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to close \"%s\"", filename_s);
					success_flag = false;
				}

			if (!success_flag)
				{
					remove (filename_s);
				}
		}
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "Failed to open \"%s\" for writing", filename_s);
		}

	return success_flag;
}


/**
 * Check whether a filename has a given extension, ignoring case.
 *
 * @param filename_s The filename to check.
 * @param extension_s The extension without the leading dot e.g. "png".
 * @return <code>true</code> if the filename has the extension, <code>false</code> otherwise.
 */
static bool HasFileExtension (const char * const filename_s, const char * const extension_s)
{
	const char *dot_s = strrchr (filename_s, '.');

	return ((dot_s != NULL) && (Stricmp (dot_s + 1, extension_s) == 0));
}


/*
 * Each Plot will have a directory like <study id>/Plot_<study index>. There will be a metadata
 * directory called metadata where all of the image metadata goes
 * Then there will be a named directory for each image e.g. "original" or "rotated",
 * with each of these will have a subdirectory for thumbnails
 *
 *
 * So we have
 *
 * PLOT directory
 *   |
 *   -- images directory
 *     |
 *     -- thumbnails directory
 *   |
 *   -- rotated directory
 *     |
 *     -- rotated thumbnails directory
 *   |
 *   -- metadata directory
 *
 */
static bool CreateRootPlotDirectories (const char * const plot_dir_s)
{
	bool success_flag = false;

	if (EnsureDirectoryExists (plot_dir_s))
		{
			if (EnsureSubdirectoryExists (plot_dir_s, S_METADATA_DIR_S, NULL))
				{
					success_flag = true;
				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureSubdirectoryExists () failed for \"%s\", \"%s\"", plot_dir_s, S_METADATA_DIR_S);
				}

		}		/* if (EnsureDirectoryExists (plot_dir_s)) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureDirectoryExists () failed for \"%s\"", plot_dir_s);
		}

	return success_flag;
}


static bool CreatePlotImageDirectory (const char * const plot_dir_s, const char * const subdirectory_s)
{
	bool success_flag = false;

	if (EnsureDirectoryExists (plot_dir_s))
		{
			char *full_subdirectory_path_s = NULL;

			if (EnsureSubdirectoryExists (plot_dir_s, subdirectory_s, &full_subdirectory_path_s))
				{
					if (EnsureSubdirectoryExists (full_subdirectory_path_s, S_THUMBNAILS_DIR_S, NULL))
						{
							success_flag = true;
						}
					else
						{
							PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureSubdirectoryExists () failed for \"%s\", \"%s\"", full_subdirectory_path_s, S_THUMBNAILS_DIR_S);
						}

					if (full_subdirectory_path_s)
						{
							FreeCopiedString (full_subdirectory_path_s);
						}

				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureSubdirectoryExists () failed for \"%s\", \"%s\"", plot_dir_s, subdirectory_s);
				}

		}		/* if (EnsureDirectoryExists (plot_dir_s)) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureDirectoryExists () failed for \"%s\"", plot_dir_s);
		}

	return success_flag;
}



/**
 * Make sure that a subdirectory exists within a given parent directory.
 *
 * @param parent_dir_s The parent directory.
 * @param subdir_s The name of the subdirectory.
 * @param full_subdir_ss If this is not <code>NULL</code>, then upon success the full path
 * of the subdirectory will be stored here and the caller is responsible for freeing it with
 * FreeCopiedString (). If this is <code>NULL</code>, then the path will be freed.
 * @return <code>true</code> if the subdirectory exists, <code>false</code> otherwise.
 */
static bool EnsureSubdirectoryExists (const char * const parent_dir_s, const char * const subdir_s, char **full_subdir_ss)
{
	bool success_flag = false;
	char *full_subdir_s = MakeFilename (parent_dir_s, subdir_s);

	if (full_subdir_s)
		{
			if (EnsureDirectoryExists (full_subdir_s))
				{
					success_flag = true;
				}
			else
				{
					PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "EnsureDirectoryExists () failed for \"%s\"", full_subdir_s);
				}

			if (success_flag && full_subdir_ss)
				{
					*full_subdir_ss = full_subdir_s;
				}
			else
				{
					FreeCopiedString (full_subdir_s);
				}

		}		/* if (full_subdir_s) */
	else
		{
			PrintErrors (STM_LEVEL_SEVERE, __FILE__, __LINE__, "MakeFilename () failed for \"%s\" and \"%s\"", parent_dir_s, subdir_s);
		}

	return success_flag;
}


static bool GetStudyIndex (const char * const plot_s, uint32 *index_p)
{
	bool success_flag = false;
	const char *c_p = plot_s;
	const char *start_p = NULL;

	/* Get the start of the plot index */
	while ((*c_p != '\0') && (start_p == NULL))
		{
			if (isdigit (*c_p))
				{
					start_p = c_p;
				}
			else
				{
					++ c_p;
				}
		}

	if (start_p)
		{
			char *end_p = NULL;
			unsigned long i;

			errno = 0;

			i = strtoul (start_p, &end_p, 10);

			if (errno == 0)
				{
					*index_p = i;
					success_flag = true;
				}

		}


	return success_flag;
}


static char **GetImageFilenamesForMatching (const char * const root_path_s)
{
	const size_t num_patterns = 4;
	const char *patterns_ss [] = { "*.png", "*.jpeg", "*.jpg", "*.gif" };

	char **paths_ss = (char **) AllocMemoryArray (num_patterns + 1, (sizeof (char *)));

	if (paths_ss)
		{
			uint32 i = 0;
			char **path_ss = paths_ss;
			const char **pattern_ss = patterns_ss;
			bool success_flag = true;

			while (i < num_patterns)
				{
					char *filename_s = MakeFilename (root_path_s, *pattern_ss);

					if (filename_s)
						{
							*path_ss = filename_s;

							++ i;
							++ path_ss;
							++ pattern_ss;
						}
					else
						{
							i = num_patterns;
							success_flag = false;
						}

				}		/* while (i < num_patterns) */

			if (success_flag)
				{
					return paths_ss;
				}
			else
				{
					path_ss = paths_ss;

					while (*path_ss)
						{
							FreeCopiedString (*path_ss);
							++ path_ss;;
						}

					FreeMemory (paths_ss);
				}

		}		/* if (paths_ss) */

	return NULL;
}




static bool MatchFilesOnly (const void * const data_p)
{
	bool match_flag = false;
	const struct dirent * const entry_p = (const struct dirent * const) data_p;

	if (entry_p -> d_type == DT_UNKNOWN)
		{

		}
	else
		{
			if (entry_p -> d_type == DT_REG)
				{
					match_flag = true;
				}
		}

	return match_flag;
}



static bool MatchDirectoriesOnly (const void * const data_p)
{
	bool match_flag = false;
	const struct dirent * const entry_p = (const struct dirent * const) data_p;

	if (entry_p -> d_type == DT_UNKNOWN)
		{

		}
	else
		{
			if (entry_p -> d_type == DT_DIR)
				{
					match_flag = true;
				}
		}

	return match_flag;
}



static int SortByName (const void *v0_p, const void *v1_p)
{
	const StringListNode **sln_0_pp = (const StringListNode **) v0_p;
	const StringListNode **sln_1_pp = (const StringListNode **) v1_p;

	return Stricmp ((*sln_0_pp) -> sln_string_s, (*sln_1_pp) -> sln_string_s);
}




static bool GetImageName (const char * const full_image_filename_s, char **name_ss)
{
	bool success_flag = false;
	char *last_dot_p = strrchr (full_image_filename_s, '.');

	if (last_dot_p)
		{
			size_t length = last_dot_p - full_image_filename_s;

			if (length > 0)
				{
					char *name_s = CopyToNewString (full_image_filename_s, length, false);

					if (name_s)
						{
							*name_ss = name_s;
							success_flag = true;
						}
				}
			else
				{
					success_flag = true;
				}

		}		/* if (last_dot_p) */

	return success_flag;
}



static bool GetImageIndex (const char *value_s, int *index_p)
{
	bool success_flag = false;
	bool loop_flag = true;

	while (loop_flag)
		{
			if (*value_s == '\0')
				{
					loop_flag = false;
				}
			else if (isdigit (*value_s))
				{
					if (GetValidInteger (&value_s, index_p))
						{
							success_flag = true;
						}

					loop_flag = false;
				}
			else
				{
					++ value_s;
				}
		}



	return success_flag;
}

